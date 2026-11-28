#pragma once

#ifndef USE_EDGEMODE_JSRT
#define USE_EDGEMODE_JSRT
#endif
#include <Windows.h>
#include <jsrt.h>

#include "Console.h"
#include "Protocol.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <memory>
#include <string>
#include <vector>

namespace semod {

class ScriptHookProgram final {
    struct Api {
        HMODULE module = LoadLibraryExW(L"Chakra.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#define SEMOD_JS_API(name) decltype(&name) name = module ? reinterpret_cast<decltype(&::name)>(GetProcAddress(module, #name)) : nullptr
        SEMOD_JS_API(JsCreateRuntime);
        SEMOD_JS_API(JsDisableRuntimeExecution);
        SEMOD_JS_API(JsDisposeRuntime);
        SEMOD_JS_API(JsCreateContext);
        SEMOD_JS_API(JsGetCurrentContext);
        SEMOD_JS_API(JsSetCurrentContext);
        SEMOD_JS_API(JsSetRuntimeMemoryLimit);
        SEMOD_JS_API(JsGetGlobalObject);
        SEMOD_JS_API(JsGetPropertyIdFromName);
        SEMOD_JS_API(JsSetProperty);
        SEMOD_JS_API(JsCreateFunction);
        SEMOD_JS_API(JsRunScript);
        SEMOD_JS_API(JsSerializeScript);
        SEMOD_JS_API(JsRunSerializedScript);
        SEMOD_JS_API(JsCallFunction);
        SEMOD_JS_API(JsPointerToString);
        SEMOD_JS_API(JsStringToPointer);
        SEMOD_JS_API(JsConvertValueToString);
        SEMOD_JS_API(JsGetUndefinedValue);
        SEMOD_JS_API(JsGetAndClearException);
        SEMOD_JS_API(JsAddRef);
        SEMOD_JS_API(JsRelease);
#undef SEMOD_JS_API
        bool Ready() const noexcept {
            return JsCreateRuntime && JsDisableRuntimeExecution && JsDisposeRuntime && JsCreateContext &&
                JsGetCurrentContext && JsSetCurrentContext && JsSetRuntimeMemoryLimit &&
                JsGetGlobalObject && JsGetPropertyIdFromName && JsSetProperty &&
                JsCreateFunction && JsRunScript && JsSerializeScript && JsRunSerializedScript && JsCallFunction && JsPointerToString &&
                JsStringToPointer && JsConvertValueToString && JsGetUndefinedValue && JsGetAndClearException && JsAddRef && JsRelease;
        }
    };
    static Api& Functions() { static Api api; return api; }
    static std::wstring Wide(const std::string& value) {
        if (value.empty()) return {};
        const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            value.data(), static_cast<int>(value.size()), nullptr, 0);
        if (size <= 0) return {};
        std::wstring result(size, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), result.data(), size);
        return result;
    }
    static std::string Text(JsValueRef value, std::size_t maximumChars = 16384) {
        auto& api = Functions();
        JsValueRef string = JS_INVALID_REFERENCE;
        if (api.JsConvertValueToString(value, &string) != JsNoError) return {};
        const wchar_t* text = nullptr; size_t size = 0;
        if (api.JsStringToPointer(string, &text, &size) != JsNoError || !text || size > maximumChars) return {};
        const int length = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(size), nullptr, 0, nullptr, nullptr);
        std::string result(length, '\0');
        WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(size), result.data(), length, nullptr, nullptr);
        return result;
    }
    static JsValueRef String(const std::string& text) {
        const auto wide = Wide(text);
        JsValueRef result = JS_INVALID_REFERENCE;
        Functions().JsPointerToString(wide.data(), wide.size(), &result);
        return result;
    }

    struct alignas(MEMORY_ALLOCATION_ALIGNMENT) RuntimeState {
        std::vector<unsigned char> bytecode;std::wstring serializedSource;
        SLIST_ENTRY retired{};
        JsRuntimeHandle runtime = JS_INVALID_RUNTIME_HANDLE;
        JsContextRef context = JS_INVALID_REFERENCE;
        JsValueRef callback = JS_INVALID_REFERENCE;
        std::atomic<std::uint64_t> state{0}; // generation | idle(0), executing(1), interrupted(2)
        std::atomic<std::int64_t> deadline{0};
        std::uint64_t generation = 0; // exclusive execution owner only
        using NativeHandler = std::string (*)(void*,const std::string&);
        NativeHandler handler=nullptr;
        void* handlerContext=nullptr;
        unsigned logs = 0;
        std::string log;
        bool counted = false;
    };
    static std::int64_t ClockNs() noexcept {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    // Neither this worker nor the watchdog dereferences a UE object. JSRT runtimes
    // migrate only after the previous thread unbinds its context. The shared lease
    // prevents dispose/interrupt from racing destruction or another invocation.
    struct Engine {
        SLIST_HEADER retired{};
        std::atomic<bool> accepting{true};
        std::atomic<unsigned> live{0}, queuedLogs{0}, outstanding{0};
        std::atomic<std::shared_ptr<RuntimeState>> activeInvoke{}, activeCompile{};
        std::mutex mutex;
        std::condition_variable wake;
        std::deque<std::function<void()>> jobs;
        bool stopping = false;
        std::thread compiler, watchdog;
        Engine() {
            InitializeSListHead(&retired);
            compiler = std::thread([this]{
                for (;;) {
                    std::function<void()> job;
                    {
                        std::unique_lock<std::mutex> lock(mutex);
                        wake.wait_for(lock, std::chrono::milliseconds(2), [this]{return stopping || !jobs.empty();});
                        if (!jobs.empty()) { job = std::move(jobs.front()); jobs.pop_front(); }
                        else if (stopping) { lock.unlock(); DrainRetired(); return; }
                    }
                    if (job) { try { job(); } catch (...) {} outstanding.fetch_sub(1, std::memory_order_release); }
                    DrainRetired();
                }
            });
            try { watchdog = std::thread([this]{
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
                HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
                if(!timer)timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
                struct CloseTimer {HANDLE timer;~CloseTimer(){if(timer)CloseHandle(timer);}} closeTimer{timer};
                while (accepting.load(std::memory_order_acquire) || outstanding.load(std::memory_order_acquire) || live.load(std::memory_order_acquire)) {
                    CheckDeadline(activeInvoke.load(std::memory_order_acquire));
                    CheckDeadline(activeCompile.load(std::memory_order_acquire));
                    if(timer){LARGE_INTEGER due;due.QuadPart=-10000;SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE);WaitForSingleObject(timer,10);}
                    else Sleep(1);
                }
            }); } catch (...) { accepting.store(false); {std::lock_guard<std::mutex> lock(mutex);stopping=true;} wake.notify_one();compiler.join();throw; }
        }
        static void CheckDeadline(const std::shared_ptr<RuntimeState>& r) noexcept {
            if (!r) return;
            auto state = r->state.load(std::memory_order_acquire);
            if ((state & 3) != 1 || ClockNs() < r->deadline.load(std::memory_order_acquire)) return;
            // Exact generation CAS prevents a late watchdog sample terminating a
            // subsequent call. Interrupted runtimes are never reused.
            if (r->state.compare_exchange_strong(state, (state & ~3ull) | 2,
                    std::memory_order_acq_rel)) {
                Functions().JsDisableRuntimeExecution(r->runtime);
            }
        }
        std::shared_ptr<RuntimeState> NewState() {
            auto* r = new RuntimeState(); r->counted = true;
            live.fetch_add(1, std::memory_order_relaxed);
            return std::shared_ptr<RuntimeState>(r, [this](RuntimeState* retiredState){Retire(retiredState);});
        }
        void Retire(RuntimeState* r) noexcept {
            InterlockedPushEntrySList(&retired, &r->retired);
            wake.notify_one();
        }
        void Log(std::string text) {
            if (queuedLogs.fetch_add(1, std::memory_order_acq_rel) >= 256) {
                queuedLogs.fetch_sub(1, std::memory_order_release); return;
            }
            try { auto* r = new RuntimeState(); r->log = std::move(text); Retire(r); }
            catch (...) { queuedLogs.fetch_sub(1, std::memory_order_release); }
        }
        void DrainRetired() noexcept {
            auto* item = InterlockedFlushSList(&retired);
            auto& api = Functions();
            while (item) {
                auto* r = CONTAINING_RECORD(item, RuntimeState, retired); item = item->Next;
                if (r->counted) {
                    if (r->callback != JS_INVALID_REFERENCE) api.JsRelease(r->callback, nullptr);
                    if (r->context != JS_INVALID_REFERENCE) api.JsRelease(r->context, nullptr);
                    if (r->runtime != JS_INVALID_RUNTIME_HANDLE) api.JsDisposeRuntime(r->runtime);
                    live.fetch_sub(1, std::memory_order_release);
                } else {
                    LogInfo("[SECOMMAND Hook] %s", r->log.c_str());
                    queuedLogs.fetch_sub(1, std::memory_order_release);
                }
                delete r;
            }
        }
        bool Submit(std::function<void()> job) {
            std::lock_guard<std::mutex> lock(mutex);
            if (!accepting.load(std::memory_order_acquire) || jobs.size() >= 8) return false;
            jobs.push_back(std::move(job)); outstanding.fetch_add(1, std::memory_order_release); wake.notify_one(); return true;
        }
        void Shutdown() noexcept {
            if (!accepting.exchange(false, std::memory_order_acq_rel)) return;
            // Called by the DLL bootstrap AFTER hook rules have been cleared.
            // Join here, never from a UE callback or under the loader lock.
            // Existing script leases retire asynchronously as in-flight calls end.
            while (outstanding.load(std::memory_order_acquire) || live.load(std::memory_order_acquire)) { wake.notify_one(); Sleep(1); }
            if (watchdog.joinable()) watchdog.join();
            { std::lock_guard<std::mutex> lock(mutex); stopping = true; }
            wake.notify_one(); if (compiler.joinable()) compiler.join();
        }
        ~Engine() { Shutdown(); }
    };
    static Engine& Host() {
        // Thread joins must never run in a CRT static destructor under the DLL
        // loader lock (process termination may have already stopped all workers).
        // Bootstrap explicitly shuts this host down before controlled unloading;
        // retain the small host object so late deleters still have a valid target.
        static Engine* engine = new Engine(); return *engine;
    }
    static inline std::atomic<bool> hostStarted_{false};
    static inline std::atomic_flag invokeLane_ = ATOMIC_FLAG_INIT;
    static inline thread_local RuntimeState* current_ = nullptr;
    static void CallHandlerCpp(RuntimeState* state,const std::string& request,std::string* output){
        *output=state->handler(state->handlerContext,request);
    }
    static bool CallHandlerProtected(RuntimeState* state,const std::string& request,std::string* output){
        // Keep an engine access fault inside the native bridge. Unwinding an
        // SEH exception through Chakra would strand its context and invoke lane.
        // C++ exceptions retain their normal RAII path in Native's catch below.
        __try{CallHandlerCpp(state,request,output);return true;}
        __except((GetExceptionCode()==EXCEPTION_ACCESS_VIOLATION || GetExceptionCode()==EXCEPTION_IN_PAGE_ERROR)
            ?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH){return false;}
    }
    static JsValueRef CALLBACK Native(JsValueRef, bool, JsValueRef* args,
        unsigned short count, void*) {
        try {

            if (!current_ || (current_->state.load(std::memory_order_acquire) & 3) != 1 ||
                ClockNs() >= current_->deadline.load(std::memory_order_acquire))
                return String("{\"ok\":false,\"error\":\"hook_execution_budget\"}");
            if (count != 3) return String("{\"ok\":false,\"error\":\"hook_native_arguments\"}");
            const auto command = Text(args[1]);
            // No reentrant game command, allocation, GC, reflection scan or pipe
            // wait inside the synchronous interception lane. HookAsync supports
            // the entire normal language and dispatches UE operations safely.
            if(command=="__secmd_frame_op" && current_->handler){
                std::string output;
                if(!CallHandlerProtected(current_,Text(args[2],16384),&output)){
                    const auto token=current_->state.load(std::memory_order_acquire);
                    current_->state.store((token&~3ull)|2,std::memory_order_release);
                    return String("{\"ok\":false,\"error\":\"controlled_native_access_fault\"}");
                }
                return String(output);
            }
            if (command != "__secmd_log")
                return String("{\"ok\":false,\"error\":\"synchronous_hook_use_HookAsync_for_native_calls\"}");
            if (++current_->logs <= 4) Host().Log(Text(args[2],2048));
            return String("{\"ok\":true,\"data\":null}");
        } catch (...) {
            return String("{\"ok\":false,\"error\":\"hook_native_exception\"}");
        }
    }
    std::shared_ptr<RuntimeState> runtime_;
    std::atomic_flag busy_ = ATOMIC_FLAG_INIT;
    static std::uint64_t Begin(const std::shared_ptr<RuntimeState>& r, std::int64_t budgetNs) {
        const auto generation = (r->generation += 4);
        r->logs = 0; r->deadline.store(ClockNs() + budgetNs, std::memory_order_release);
        r->state.store(generation | 1, std::memory_order_release); return generation | 1;
    }
    static void End(const std::shared_ptr<RuntimeState>& r, std::uint64_t token) noexcept {
        r->state.compare_exchange_strong(token, token & ~3ull, std::memory_order_acq_rel);
    }
    static std::shared_ptr<ScriptHookProgram> CompileHere(const std::string& source, std::string* error) {
        auto& api = Functions();
        if (!api.Ready()) { *error = "hook_script_engine_unavailable"; return {}; }
        auto program = std::make_shared<ScriptHookProgram>();
        auto r = Host().NewState(); program->runtime_ = r;
        const auto flags = static_cast<JsRuntimeAttributes>(JsRuntimeAttributeDisableNativeCodeGeneration | JsRuntimeAttributeAllowScriptInterrupt);
        if (api.JsCreateRuntime(flags, nullptr, &r->runtime) != JsNoError ||
            api.JsSetRuntimeMemoryLimit(r->runtime, 32u << 20) != JsNoError ||
            api.JsCreateContext(r->runtime, &r->context) != JsNoError) {
            *error = "hook_script_runtime_creation_failed"; return {};
        }
        JsContextRef previous = JS_INVALID_REFERENCE;
        api.JsAddRef(r->context, nullptr); api.JsGetCurrentContext(&previous);
        api.JsSetCurrentContext(r->context);
        struct CompileRestore { Api& api;JsContextRef previous; ~CompileRestore(){api.JsSetCurrentContext(previous);Host().activeCompile.store({},std::memory_order_release);current_=nullptr;} } restore{api,previous};
        JsValueRef global = JS_INVALID_REFERENCE, native = JS_INVALID_REFERENCE;
        JsPropertyIdRef property = JS_INVALID_REFERENCE;
        api.JsGetGlobalObject(&global); api.JsCreateFunction(&Native, nullptr, &native);
        api.JsGetPropertyIdFromName(L"__native", &property); api.JsSetProperty(global, property, native, true);
        const auto wide = Wide(source);
        const auto token = Begin(r, 250000000); current_ = r.get();
        Host().activeCompile.store(r, std::memory_order_release);
        // Force deferred function bytecode generation on the compiler worker,
        // instead of parsing the first deep callback on UE's physics thread.
        r->serializedSource=wide;unsigned long size=0;
        auto code=api.JsSerializeScript(r->serializedSource.c_str(),nullptr,&size);
        if(code==JsNoError && size && size<=(16u<<20)){
            r->bytecode.resize(size);code=api.JsSerializeScript(r->serializedSource.c_str(),r->bytecode.data(),&size);
            if(code==JsNoError)code=api.JsRunSerializedScript(r->serializedSource.c_str(),r->bytecode.data(),JS_SOURCE_CONTEXT_NONE,L"secommand-hook",&r->callback);
        }else if(code==JsNoError)code=JsErrorOutOfMemory;
        End(r, token); Host().activeCompile.store({}, std::memory_order_release); current_ = nullptr;
        if (code == JsNoError) api.JsAddRef(r->callback, nullptr);
        else {
            JsValueRef exception = JS_INVALID_REFERENCE; api.JsGetAndClearException(&exception);
            *error = "hook_script_compile_failed:" + Text(exception); r->callback = JS_INVALID_REFERENCE;
        }
        api.JsSetCurrentContext(previous);
        if (code != JsNoError || (r->state.load(std::memory_order_acquire) & 3) == 2) return {};
        return program;
    }
public:
    static bool WithinNativeBudget() noexcept {return current_ && (current_->state.load(std::memory_order_acquire)&3)==1 && ClockNs()<current_->deadline.load(std::memory_order_acquire);}
    // Only the pipe worker waits for compilation; registration later resolves
    // the target UFunction on the validated game-thread dispatcher.
    static std::shared_ptr<ScriptHookProgram> Compile(const std::string& source, std::string* error) {
        if (source.size() > (2u << 20)) { *error = "hook_script_size_limit"; return {}; }
        auto promise = std::make_shared<std::promise<std::pair<std::shared_ptr<ScriptHookProgram>, std::string>>>();
        auto result = promise->get_future();
        Engine* engine=nullptr;
        try { engine=&Host();hostStarted_.store(true, std::memory_order_release); }
        catch (...) { *error="hook_worker_initialization_failed";return {}; }
        if (!engine->Submit([source, promise]{
            try { std::string error; auto program = CompileHere(source, &error); promise->set_value({std::move(program), std::move(error)}); }
            catch (...) { promise->set_value({{}, "hook_script_compile_exception"}); }
        })) { *error = "hook_compile_queue_full_or_stopping"; return {}; }
        auto completed = result.get(); *error = std::move(completed.second); return std::move(completed.first);
    }
    static void Shutdown() noexcept { if (hostStarted_.load(std::memory_order_acquire)) Host().Shutdown(); }
    bool ReadyForInvoke() const noexcept {
        return runtime_ && !busy_.test(std::memory_order_relaxed) &&
            (runtime_->state.load(std::memory_order_acquire) & 3) != 2;
    }
    using NativeHandler = std::string (*)(void*,const std::string&);
    bool Invoke(const std::string& eventJson, NativeHandler handler=nullptr,void* handlerContext=nullptr,
                std::string* output=nullptr,std::int64_t budgetNs=1000000) {
        if(output)output->clear();
        // Thread-local recursion guard plus nonwaiting exclusive runtime guard.
        if (!ReadyForInvoke() || current_ || !Host().accepting.load(std::memory_order_acquire)) return false;
        if (invokeLane_.test_and_set(std::memory_order_acquire)) return false;
        struct UnlockLane { ~UnlockLane(){invokeLane_.clear(std::memory_order_release);} } unlockLane;
        if (busy_.test_and_set(std::memory_order_acquire)) return false;
        struct Unlock { std::atomic_flag& busy; ~Unlock(){busy.clear(std::memory_order_release);} } unlock{busy_};
        auto r = runtime_; auto& api = Functions();
        JsContextRef previous = JS_INVALID_REFERENCE; api.JsGetCurrentContext(&previous);
        r->handler=handler;r->handlerContext=handlerContext;
        const auto token = Begin(r, std::clamp<std::int64_t>(budgetNs,50000,4000000)); current_ = r.get();
        Host().activeInvoke.store(r, std::memory_order_release);
        struct Restore {
            Api& api; JsContextRef previous; std::shared_ptr<RuntimeState> state; std::uint64_t token;
            ~Restore(){state->handler=nullptr;state->handlerContext=nullptr;api.JsSetCurrentContext(previous);End(state,token);Host().activeInvoke.store({},std::memory_order_release);current_=nullptr;}
        } restore{api, previous, r, token};
        try {
            if (api.JsSetCurrentContext(r->context) != JsNoError) return false;
            JsValueRef undefined = JS_INVALID_REFERENCE, result = JS_INVALID_REFERENCE;
            api.JsGetUndefinedValue(&undefined);
            JsValueRef args[] = {undefined, String(eventJson)};
            const auto code = api.JsCallFunction(r->callback, args, 2, &result);
            if (code != JsNoError) {
                JsValueRef exception = JS_INVALID_REFERENCE; api.JsGetAndClearException(&exception);
                r->state.store((token & ~3ull) | 2, std::memory_order_release);
                Host().Log("Synchronous Hook disabled: " + Text(exception)); return false;
            }
            if (ClockNs() >= r->deadline.load(std::memory_order_acquire) || (r->state.load(std::memory_order_acquire) & 3) != 1) {
                r->state.store((token & ~3ull) | 2,std::memory_order_release);
                Host().Log("Synchronous Hook disabled: execution time budget exceeded.");return false;
            }
            const auto text = Text(result,16384); if(output)*output=text; bool block = text == "true";
            if (!block) TryExtractJsonBool(text, "block", &block); return block;
        } catch (...) {
            r->state.store((token & ~3ull) | 2, std::memory_order_release);
            Host().Log("Synchronous Hook disabled after native exception."); return false;
        }
    }
};
} // namespace semod
