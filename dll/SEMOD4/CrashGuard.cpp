#include "CrashGuard.h"

#include "Console.h"

#include "CoreUObject_classes.hpp"

#include <DbgHelp.h>
#include <Psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>

#pragma comment(lib, "Dbghelp.lib")
#pragma comment(lib, "Psapi.lib")

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace semod {
namespace {

thread_local CrashGuard::Snapshot gThreadSnapshot{};
std::once_flag gSymbolsOnce;
SRWLOCK gCrashLogLock = SRWLOCK_INIT;

std::filesystem::path CrashLogDirectory() {
    wchar_t modulePath[MAX_PATH]{};
    GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), modulePath, MAX_PATH);
    std::filesystem::path directory =
        std::filesystem::path(modulePath).parent_path() / L"SEMOD_Free_Data" / L"CrashLogs";
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    return directory;
}

std::string ExceptionName(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "Access Violation";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "Array Bounds Exceeded";
    case EXCEPTION_BREAKPOINT: return "Breakpoint";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "Datatype Misalignment";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "Float Divide By Zero";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "Illegal Instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "Integer Divide By Zero";
    case EXCEPTION_STACK_OVERFLOW: return "Stack Overflow";
    default: return "Unknown";
    }
}

std::string ModuleAndOffset(std::uintptr_t address) {
    if (!address) return "<unknown>";
    HMODULE module = nullptr;
    if (!GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(address), &module) || !module) {
        std::ostringstream out;
        out << "0x" << std::hex << std::uppercase << address;
        return out.str();
    }
    char path[MAX_PATH]{};
    GetModuleFileNameA(module, path, MAX_PATH);
    std::string name(path);
    const std::size_t slash = name.find_last_of("\\/");
    if (slash != std::string::npos) name.erase(0, slash + 1);
    std::ostringstream out;
    out << name << " + 0x" << std::hex << std::uppercase
        << (address - reinterpret_cast<std::uintptr_t>(module));
    return out.str();
}

void CopyUtf8ToClipboard(const std::string& text) noexcept {
    if (text.empty()) return;
    const int wideLength = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (wideLength <= 0) return;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE,
        static_cast<SIZE_T>(wideLength + 1) * sizeof(wchar_t));
    if (!memory) return;
    auto* buffer = static_cast<wchar_t*>(GlobalLock(memory));
    if (!buffer) {
        GlobalFree(memory);
        return;
    }
    MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), buffer, wideLength);
    buffer[wideLength] = L'\0';
    GlobalUnlock(memory);
    if (!OpenClipboard(nullptr)) {
        GlobalFree(memory);
        return;
    }
    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, memory)) {
        CloseClipboard();
        GlobalFree(memory);
        return;
    }
    CloseClipboard();
    // Clipboard owns `memory` after SetClipboardData succeeds.
}

std::string CurrentStack() {
    std::call_once(gSymbolsOnce, [] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    });

    std::array<void*, 48> frames{};
    const USHORT count = CaptureStackBackTrace(
        0, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
    std::ostringstream out;
    HANDLE process = GetCurrentProcess();
    std::array<unsigned char, sizeof(SYMBOL_INFO) + MAX_SYM_NAME> buffer{};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer.data());
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = MAX_SYM_NAME;
    for (USHORT i = 0; i < count; ++i) {
        const auto address = reinterpret_cast<std::uintptr_t>(frames[i]);
        DWORD64 displacement = 0;
        out << "[" << std::setw(2) << std::setfill('0') << std::dec << i << "] ";
        if (SymFromAddr(process, static_cast<DWORD64>(address), &displacement, symbol)) {
            out << symbol->Name << " + 0x" << std::hex << std::uppercase
                << displacement << " (" << ModuleAndOffset(address) << ")";
        } else {
            out << ModuleAndOffset(address);
        }
        out << '\n';
    }
    return out.str();
}

} // namespace

CrashGuard& CrashGuard::Instance() noexcept {
    static CrashGuard guard;
    return guard;
}

void CrashGuard::SetEnabled(bool enabled) noexcept {
    enabled_.store(enabled, std::memory_order_release);
    LogInfo("Native CrashGuard %s.", enabled ? "enabled" : "disabled");
}

bool CrashGuard::IsEnabled() const noexcept {
    return enabled_.load(std::memory_order_acquire);
}

LONG CrashGuard::CaptureFilter(EXCEPTION_POINTERS* info) noexcept {
    Snapshot snapshot{};
    snapshot.threadId = GetCurrentThreadId();
    if (info && info->ExceptionRecord) {
        snapshot.code = info->ExceptionRecord->ExceptionCode;
#ifdef _WIN64
        if (info->ContextRecord) {
            snapshot.instruction = static_cast<std::uintptr_t>(info->ContextRecord->Rip);
            const auto* c = info->ContextRecord;
            const std::uintptr_t registers[] = {c->Rax,c->Rcx,c->Rdx,c->Rbx,c->Rsp,c->Rbp,
                c->Rsi,c->Rdi,c->R8,c->R9,c->R10,c->R11,c->R12,c->R13,c->R14,c->R15};
            std::copy(std::begin(registers), std::end(registers), snapshot.registers);
            // Read only the current thread's committed stack extent. A bad
            // register must not turn diagnostic capture into a second fault.
            __try {
                const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
                const auto low = reinterpret_cast<std::uintptr_t>(tib->StackLimit);
                const auto high = reinterpret_cast<std::uintptr_t>(tib->StackBase);
                if (c->Rsp >= low && c->Rsp < high) {
                    const auto available = (high - c->Rsp) / sizeof(std::uintptr_t);
                    const auto count = (std::min)(available, std::size(snapshot.stackWords));
                    const auto* words = reinterpret_cast<const std::uintptr_t*>(c->Rsp);
                    for (std::size_t i = 0; i < count; ++i) {
                        snapshot.stackWords[i] = words[i];
                        ++snapshot.stackWordCount;
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
#else
        if (info->ContextRecord) {
            snapshot.instruction = static_cast<std::uintptr_t>(info->ContextRecord->Eip);
        }
#endif
        if (snapshot.code == EXCEPTION_ACCESS_VIOLATION &&
            info->ExceptionRecord->NumberParameters >= 2) {
            snapshot.accessType = info->ExceptionRecord->ExceptionInformation[0];
            snapshot.faultAddress = static_cast<std::uintptr_t>(
                info->ExceptionRecord->ExceptionInformation[1]);
            snapshot.hasAccessAddress = true;
        }
    }
    gThreadSnapshot = snapshot;
    return EXCEPTION_EXECUTE_HANDLER;
}

CrashGuard::Snapshot CrashGuard::ConsumeThreadSnapshot() noexcept {
    const Snapshot snapshot = gThreadSnapshot;
    gThreadSnapshot = {};
    return snapshot;
}

std::string CrashGuard::WriteReport(
    SDK::UFunction* function,
    bool originalProcessEvent,
    const Snapshot& snapshot,
    const char* scope) noexcept {
    try {
        const std::string functionName = function
            ? function->GetFullName()
            : std::string("<null UFunction>");
        return WriteReportNamed(
            functionName.c_str(), originalProcessEvent, snapshot, scope);
    } catch (...) {
        return WriteReportNamed(
            "<failed to read UFunction name>",
            originalProcessEvent,
            snapshot,
            scope);
    }
}

std::string CrashGuard::WriteReportNamed(
    const char* functionName,
    bool originalProcessEvent,
    const Snapshot& snapshot,
    const char* scope) noexcept {
    try {
        const std::string safeFunctionName =
            functionName && *functionName
                ? functionName
                : "<unknown UFunction>";
        SYSTEMTIME local{};
        GetLocalTime(&local);
        std::ostringstream report;
        report << "================ SEMOD V5 CrashGuard ================\n"
               << "Time: " << std::setfill('0') << std::setw(4) << local.wYear << '-'
               << std::setw(2) << local.wMonth << '-' << std::setw(2) << local.wDay
               << ' ' << std::setw(2) << local.wHour << ':' << std::setw(2) << local.wMinute
               << ':' << std::setw(2) << local.wSecond << '.' << std::setw(3)
               << local.wMilliseconds << "\n"
               << "Protected call: "
               << (scope && *scope
                       ? scope
                       : (originalProcessEvent
                              ? "game UObject::ProcessEvent"
                              : "SEMOD event hook"))
               << "\nFunction: " << safeFunctionName << "\n"
               << "Exception: 0x" << std::hex << std::uppercase << snapshot.code
               << " (" << ExceptionName(snapshot.code) << ")\n"
               << "Instruction: " << ModuleAndOffset(snapshot.instruction) << "\n";
        if (snapshot.hasAccessAddress) {
            const char* access = snapshot.accessType == 0 ? "READ" :
                (snapshot.accessType == 1 ? "WRITE" : "EXECUTE");
            report << "Access: " << access << " 0x" << std::hex << std::uppercase
                   << snapshot.faultAddress << '\n';
        }
        report << "Faulting thread: " << std::dec << snapshot.threadId << '\n';
        static const char* names[] = {"RAX","RCX","RDX","RBX","RSP","RBP","RSI","RDI",
            "R8","R9","R10","R11","R12","R13","R14","R15"};
        for (unsigned i = 0; i < 16; ++i)
            report << names[i] << "=0x" << std::hex << std::uppercase << snapshot.registers[i]
                   << (i % 4 == 3 ? '\n' : ' ');
        report << "Fault-context stack words (not an unwound call stack):\n";
        for (unsigned i = 0; i < (std::min)(snapshot.stackWordCount, 16u); ++i)
            report << "[RSP+0x" << std::hex << i * sizeof(std::uintptr_t) << "] 0x"
                   << snapshot.stackWords[i] << " (" << ModuleAndOffset(snapshot.stackWords[i]) << ")\n";
        report << "Handler stack:\n" << CurrentStack()
               << "======================================================\n";

        const std::string text = report.str();
        AcquireSRWLockExclusive(&gCrashLogLock);
        const auto directory = CrashLogDirectory();
        wchar_t filename[96]{};
        swprintf_s(filename, L"SEMOD4_%04u%02u%02u_%02u%02u%02u_%03u.log",
            local.wYear, local.wMonth, local.wDay,
            local.wHour, local.wMinute, local.wSecond, local.wMilliseconds);
        std::ofstream file(directory / filename, std::ios::binary | std::ios::trunc);
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.close();
        ReleaseSRWLockExclusive(&gCrashLogLock);
        CopyUtf8ToClipboard(text);
        LogError("CrashGuard captured 0x%08lX in %s; report saved to SEMOD_Free_Data\\CrashLogs and copied to clipboard.",
            static_cast<unsigned long>(snapshot.code), safeFunctionName.c_str());
        return text;
    } catch (...) {
        LogError("CrashGuard failed to write the detailed crash report.");
        return {};
    }
}

} // namespace semod
