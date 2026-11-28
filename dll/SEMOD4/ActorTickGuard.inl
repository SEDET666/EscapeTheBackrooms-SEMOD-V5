// Included by CrashDetector.cpp. This protects the actual native actor tick
// boundary, not UFunction::ProcessEvent. It never changes an exception RIP or
// invents a return address. Returning from ExecuteTick leaves UE's task-graph
// completion/TaskPointer cleanup in FTickFunctionTask::DoTask intact.
namespace {
static_assert(offsetof(SDK::AActor, PrimaryActorTick) == 0x28);
static_assert(sizeof(SDK::FActorTickFunction) == 0x30);
using ActorTickExecute = void(__fastcall*)(void*, float, int, int, const void*);
ActorTickExecute gActorTickOriginal = nullptr;
void* gActorTickTarget = nullptr;
std::atomic<bool> gActorTickEnabled{false};
std::uintptr_t gTickCodeBegin = 0, gTickCodeEnd = 0;
std::atomic<ULONGLONG> gNextTickReport{0};
struct TickIdentity {
    SDK::AActor* actor = nullptr;
    void* table = nullptr;
    void* target = nullptr;
    int index = -1, serial = 0;
};
struct TickQuarantine {
    std::atomic<std::uintptr_t> actor{0};
    std::atomic<int> index{-1}, serial{0};
    std::atomic<std::uint64_t> generation{0};
};
TickQuarantine gTickQuarantine[1024];

bool TickCodePointer(const void* pointer) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(pointer);
    if (address >= gTickCodeBegin && address < gTickCodeEnd) return true;
    if (address < 0x10000) return false;
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(pointer, &memory, sizeof(memory)) ||
        memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD)) return false;
    const auto protection = memory.Protect & 0xff;
    return protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}

bool ReadTickIdentity(void* tick, int tickType, TickIdentity* identity) noexcept {
    // This ABI is attested against the live FActorTickFunction ExecuteTick
    // implementation before the hook is enabled. Never guess a slot after an
    // engine update. Every object/table read remains inside the local SEH.
    auto* actor = *reinterpret_cast<SDK::AActor**>(static_cast<unsigned char*>(tick) + 0x28);
    identity->actor = actor;
    if (!actor || &actor->PrimaryActorTick != tick || !SDK::UObject::GObjects) return false;
    const int index = actor->Index;
    identity->index = index;
    auto* array = SDK::UObject::GObjects.operator->();
    if (index < 0 || index >= array->Num() || array->GetByIndex(index) != actor) return false;
    auto* item = &array->GetDecrytedObjPtr()[index / 0x10000][index % 0x10000];
    std::uint32_t flags = 0;
    std::memcpy(&flags, reinterpret_cast<unsigned char*>(item) + 8, sizeof(flags));
    std::memcpy(&identity->serial, reinterpret_cast<unsigned char*>(item) + 16, sizeof(int));
    if (flags & ((1u << 28) | (1u << 29))) return false; // Unreachable/PendingKill
    auto** table = reinterpret_cast<void**>(actor->VTable);
    identity->table = table;
    if (!table) return false;
    identity->target = table[0x408 / sizeof(void*)];
    if (!TickCodePointer(identity->target)) return false;
    if (tickType == 1 && !TickCodePointer(table[0x468 / sizeof(void*)])) return false;
    return true;
}

bool TickIsQuarantined(const TickIdentity& identity) noexcept {
    const auto key = reinterpret_cast<std::uintptr_t>(identity.actor);
    auto& entry = gTickQuarantine[(key >> 4) % 1024];
    return entry.actor.load(std::memory_order_acquire) == key &&
        entry.index.load(std::memory_order_relaxed) == identity.index &&
        entry.serial.load(std::memory_order_relaxed) == identity.serial &&
        entry.generation.load(std::memory_order_relaxed) == GameThreadDispatcher::Instance().WorldGeneration();
}
void QuarantineTick(const TickIdentity& identity) noexcept {
    if (!identity.actor || identity.index < 0) return;
    const auto key = reinterpret_cast<std::uintptr_t>(identity.actor);
    auto& entry = gTickQuarantine[(key >> 4) % 1024];
    entry.actor.store(0, std::memory_order_release);
    entry.index.store(identity.index, std::memory_order_relaxed);
    entry.serial.store(identity.serial, std::memory_order_relaxed);
    entry.generation.store(GameThreadDispatcher::Instance().WorldGeneration(), std::memory_order_relaxed);
    entry.actor.store(key, std::memory_order_release);
}

LONG TickExceptionFilter(EXCEPTION_POINTERS* info) noexcept {
    if (!info || !info->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    switch (info->ExceptionRecord->ExceptionCode) {
    case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ILLEGAL_INSTRUCTION: case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_DIVIDE_BY_ZERO: case EXCEPTION_DATATYPE_MISALIGNMENT:
        return CrashGuard::CaptureFilter(info);
    default: return EXCEPTION_CONTINUE_SEARCH;
    }
}

void ReportTickFault(const TickIdentity& identity, void* tick, bool faulted, const CrashGuard::Snapshot& snapshot) noexcept {
    const auto now = GetTickCount64();
    auto next = gNextTickReport.load(std::memory_order_relaxed);
    if (now >= next && gNextTickReport.compare_exchange_strong(next, now + 2000)) {
        LogWarning("[NativeTickGuard] %s actor=%p index=%d serial=%d table=%p TickActor=%p tick=%p; UE task completion preserved.",
            faulted ? "fault quarantined" : "invalid dispatch rejected", identity.actor,
            identity.index, identity.serial, identity.table, identity.target, tick);
        if (faulted) (void)CrashGuard::Instance().WriteReportNamed("Actor native Tick", true, snapshot, "FActorTickFunction::ExecuteTick");
    }
}

void __fastcall GuardedActorTick(void* tick, float delta, int type, int thread, const void* completion) noexcept {
    const auto original = gActorTickOriginal;
    if (!original) return;
    const auto saved = CrashDetector::SaveSafeState();
    CrashDetector::GetInsideSafeCallFlag() = true;
    CrashDetector::Get().SetSafeCallScope("FActorTickFunction::ExecuteTick", true);
    TickIdentity identity{};
    bool rejected = false, faulted = false;
    __try {
        if (!ReadTickIdentity(tick, type, &identity)) rejected = true;
        else if (!TickIsQuarantined(identity)) original(tick, delta, type, thread, completion);
    } __except (TickExceptionFilter(GetExceptionInformation())) {
        faulted = true;
    }
    const auto snapshot = faulted ? CrashGuard::ConsumeThreadSnapshot() : CrashGuard::Snapshot{};
    CrashDetector::RestoreSafeState(saved);
    if (faulted) QuarantineTick(identity);
    if (rejected || faulted) ReportTickFault(identity, tick, faulted, snapshot);
}

bool AttestActorTick(void* target) noexcept {
    __try {
        const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
        const auto pointer = reinterpret_cast<std::uintptr_t>(target);
        if (pointer < base || pointer - base >= nt->OptionalHeader.SizeOfImage) return false;
        bool executable = false;
        const auto* section = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const auto begin = base + section[i].VirtualAddress;
            const auto end = begin + section[i].Misc.VirtualSize;
            if (pointer >= begin && pointer < end) {gTickCodeBegin = begin; gTickCodeEnd = end; executable = true; break;}
        }
        if (!executable) return false;
        DWORD64 imageBase = 0;
        const auto* unwind = RtlLookupFunctionEntry(pointer, &imageBase, nullptr);
        if (!unwind || imageBase != base || base + unwind->BeginAddress != pointer ||
            unwind->EndAddress - unwind->BeginAddress < 0x80 || unwind->EndAddress - unwind->BeginAddress > 0x180) return false;
        // Full target/CustomTimeDilation/TickActor dispatch sequence from UE4.27
        // Actor.cpp. All operands, not just the first prologue, are checked.
        static const unsigned char dispatch[] = {
            0x48,0x8b,0x4b,0x28,0x4c,0x8b,0xcb,0x44,0x8b,0xc7,
            0xf3,0x0f,0x59,0xb1,0x98,0,0,0,0x48,0x8b,0x01,
            0x0f,0x28,0xce,0xff,0x90,0x08,0x04,0,0};
        const auto* bytes = static_cast<const unsigned char*>(target);
        const auto size = unwind->EndAddress - unwind->BeginAddress;
        for (unsigned i = 0; i + sizeof(dispatch) <= size; ++i)
            if (!std::memcmp(bytes + i, dispatch, sizeof(dispatch))) return true;
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

bool CrashDetector::InstallActorTickGuard() noexcept {
    if (gActorTickEnabled.load(std::memory_order_acquire)) return true;
    void* target = nullptr;
    __try {
        auto* actor = SDK::AActor::GetDefaultObj();
        if (actor) target = (*reinterpret_cast<void***>(&actor->PrimaryActorTick))[1];
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (!AttestActorTick(target)) {
        LogWarning("[NativeTickGuard] Native actor Tick ABI did not match; no engine patch installed (target=%p).", target);
        return false;
    }
    LPVOID trampoline = nullptr;
    const auto create = MH_CreateHook(target, reinterpret_cast<void*>(&GuardedActorTick), &trampoline);
    if (create != MH_OK || !trampoline) return false;
    HMODULE retained = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&GuardedActorTick), &retained)) {
        MH_RemoveHook(target);
        return false;
    }
    gActorTickOriginal = reinterpret_cast<ActorTickExecute>(trampoline);
    gActorTickTarget = target;
    const auto enable = MH_EnableHook(target);
    if (enable != MH_OK && enable != MH_ERROR_ENABLED) {MH_RemoveHook(target); gActorTickOriginal = nullptr; gActorTickTarget = nullptr; return false;}
    gActorTickEnabled.store(true, std::memory_order_release);
    LogInfo("[NativeTickGuard] Native FActorTickFunction::ExecuteTick boundary active: target=%p; UObject/dispatch validation and per-object quarantine enabled.", target);
    return true;
}

void CrashDetector::DisableActorTickGuard() noexcept {
    if (!gActorTickEnabled.exchange(false, std::memory_order_acq_rel)) return;
    if (gActorTickTarget) MH_DisableHook(gActorTickTarget);
    // Retain the trampoline until process exit: another engine thread may have
    // entered the detour immediately before disable. DLL lifetime is governed
    // by the existing host shutdown, not by map/plugin cleanup.
}
