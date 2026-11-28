#include "ScriptHookProgram.h"
#include "DebugFunctionRegistry.h"
#include <Windows.h>

#include "Console.h"
#include "CrashDetector.h"
#include "CrashGuard.h"
#include "GameThreadDispatcher.h"
#include "Hooks.h"
#include "AdmissionHook.h"
#include "NativeRuntime.h"
#include "PipeServer.h"
#include "EngineMemory.hpp"

#include <atomic>
#include <string>


namespace {

HANDLE gStopEvent = nullptr;
HMODULE gModule = nullptr;



void RunServer() noexcept {
    semod::PipeServer server(gStopEvent);
    server.Run();
}



DWORD WINAPI GuardReportThread(LPVOID) noexcept {
    // Flush deferred crash reports without adding game-thread work.
    (void)SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    while (gStopEvent &&
           WaitForSingleObject(gStopEvent, 700) == WAIT_TIMEOUT) {
        semod::CrashDetector::Instance().FlushDeferredGuardReports();
    }
    return 0;
}



void HandleBootstrapCrash(DWORD code) noexcept {
    semod::LogError(
        "Fatal structured exception in bootstrap thread: 0x%08lX",
        static_cast<unsigned long>(code));
    semod::CrashGuard::Snapshot snapshot =
        semod::CrashGuard::ConsumeThreadSnapshot();
    if (snapshot.code == 0) snapshot.code = code;
    (void)semod::CrashGuard::Instance().WriteReportNamed(
        "SEMOD bootstrap thread",
        false,
        snapshot,
        "SEMOD bootstrap thread");
}

// This function must remain strictly POD-only.  All logging, std::string and
// CrashGuard::Snapshot work lives in HandleBootstrapCrash(), outside the
// function that contains __try.  That separation fixes MSVC C2712.
void RunServerProtected() noexcept {
    __try {
        RunServer();
    } __except (semod::CrashGuard::CaptureFilter(GetExceptionInformation())) {
        HandleBootstrapCrash(GetExceptionCode());
    }
}

DWORD WINAPI BootstrapThread(LPVOID) noexcept {
    HANDLE reportThread = CreateThread(nullptr, 0, GuardReportThread, nullptr, 0, nullptr);
    if (reportThread) CloseHandle(reportThread);

    semod::ConsoleSession console;
    const bool consoleReady = console.Open();

    // Before any SDK allocation, UObject traversal or hook is allowed to run.
    // Refuse an unsupported game image safely rather than corrupt its heap.
    if (!UC::EngineMemory::ValidateLoadedImage()) {
        semod::LogError("SDK FMemory identity mismatch; SEMOD startup stopped before hooks/IPC. Game remains running. Update the matching SDK/DLL.");
        if (gStopEvent) SetEvent(gStopEvent);
        return 0;
    }
    semod::LogInfo("SDK FMemory pair verified: Free=0x%08X Realloc=0x%08X.",
        UC::EngineMemory::FreeRva, UC::EngineMemory::ReallocRva);

    semod::CrashDetector::Instance().Initialize();

    // Match SEMOD_EX main execution order: install CrashDetector first, then
    // wait for UWorld/OwningGameInstance and enable FunctionHook before the
    // Python IPC server is allowed to accept commands.  Hook protection is no
    // longer lazy and no longer depends on the UI sending its first request.
    std::string hookError;
    if (!semod::Hooks::Initialize(gStopEvent, &hookError)) {
        semod::LogError(
            "SEMOD_EX FunctionHook startup failed: %s",
            hookError.empty() ? "unknown_hook_startup_error" : hookError.c_str());
        semod::CrashDetector::Instance().Shutdown();
        return 0;
    }

    if (consoleReady) {
        semod::LogInfo("DLL loaded successfully (PID=%lu).", static_cast<unsigned long>(GetCurrentProcessId()));
        semod::LogInfo("Console output code page: UTF-8 (65001).");
        semod::LogInfo("Named pipe: \\\\.\\pipe\\SEMOD_Free");
        semod::LogInfo("Waiting for the Tauri UI connection...");
    } else {
        OutputDebugStringA("[SEMOD V5] Failed to initialize DLL console. Logs will use OutputDebugStringA.\n");
    }

    RunServerProtected();
    semod::NativeRuntime::Instance().FlushPersistentState();
    bool runtimeCleanupReady=true;
    if(semod::DebugFunctionRegistry::Instance().HasRuntimeTasks()){
        semod::GameTaskResult cleaned;std::string error;
        runtimeCleanupReady=semod::GameThreadDispatcher::Instance().Invoke([]{
            return semod::DebugFunctionRegistry::Instance().StopScriptRuntime();
        },&cleaned,1500,&error,"script_runtime.shutdown") && cleaned.ok;
        if(!runtimeCleanupReady){
            // The world may no longer tick. Never unmap code still referenced
            // by registered engine tick tables; retain the inert module then.
            HMODULE pinned=nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                reinterpret_cast<LPCWSTR>(gModule),&pinned);
            semod::LogError("Script runtime cleanup could not reach game thread; module retained to protect live engine tick tables: %s",error.c_str());
        }
    }
    semod::admission::Shutdown();
    semod::GameThreadDispatcher::Instance().Shutdown();
    semod::Hooks::Shutdown();
    if(runtimeCleanupReady)semod::ScriptHookProgram::Shutdown();
    semod::CrashDetector::Instance().Shutdown();

    semod::LogInfo("IPC server stopped.");


    return 0;
}

} // namespace

namespace semod {



} // namespace semod

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        gModule = module;
        DisableThreadLibraryCalls(module);

        // Keep DllMain minimal. Console initialization and the IPC loop run on
        // the bootstrap thread, never while the loader lock is held.
        gStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!gStopEvent) {
            OutputDebugStringA("[SEMOD V5] CreateEventW failed during DLL attach.\n");
            return FALSE;
        }

        HANDLE thread = CreateThread(nullptr, 0, BootstrapThread, nullptr, 0, nullptr);
        if (!thread) {
            OutputDebugStringA("[SEMOD V5] CreateThread failed during DLL attach.\n");
            CloseHandle(gStopEvent);
            gStopEvent = nullptr;
            return FALSE;
        }
        CloseHandle(thread);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (gStopEvent) {
            SetEvent(gStopEvent);
        }
    }
    return TRUE;
}

extern "C" __declspec(dllexport) const wchar_t* __stdcall SEMOD4_GetVersion() noexcept {
    return L"SEMOD Free 5.23 Release";
}
