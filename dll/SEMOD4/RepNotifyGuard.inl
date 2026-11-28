// Included by CrashDetector.cpp. Implements the small UE4.27
// FObjectReplicator::CallRepNotifies boundary from DataReplication.cpp after
// attesting its ENTIRE shipping body, including every native offset/call.
// The real RepLayout handles all notifications unchanged. This guard only
// wraps the complete engine call so its internal replication state is never
// reimplemented by the DLL.
namespace {
using RepNotifyEntry = void(__fastcall*)(void*, bool);
RepNotifyEntry gRepNotifyTrampoline = nullptr;
void* gRepNotifyTarget = nullptr;
std::atomic<bool> gRepNotifyEnabled{false};
std::atomic<ULONGLONG> gNextRepNotifyReport{0};
struct RepIdentity {
    SDK::UObject* object = nullptr;
    SDK::UClass* type = nullptr;
    void* table = nullptr;
    void* post = nullptr;
    int index = -1, serial = 0;
    std::uint64_t generation = 0;
};
TickQuarantine gRepNotifyQuarantine[1024];

bool ReadRepIdentity(SDK::UObject* object, RepIdentity* id) noexcept {
    __try {
        id->object = object;
        if (!object || !SDK::UObject::GObjects) return false;
        id->index = object->Index;
        auto* array = SDK::UObject::GObjects.operator->();
        if (id->index < 0 || id->index >= array->Num() ||
            array->GetByIndex(id->index) != object) return false;
        const auto* item = &array->GetDecrytedObjPtr()[id->index / 0x10000][id->index % 0x10000];
        std::uint32_t flags = 0;
        std::memcpy(&flags, reinterpret_cast<const unsigned char*>(item) + 8, 4);
        std::memcpy(&id->serial, reinterpret_cast<const unsigned char*>(item) + 16, 4);
        if (flags & ((1u << 28) | (1u << 29))) return false;
        if ((object->Flags & SDK::EObjectFlags::BeginDestroyed) ||
            (object->Flags & SDK::EObjectFlags::FinishDestroyed)) return false;
        id->type = object->Class;
        id->table = object->VTable;
        if (!id->type || !id->table) return false;
        id->post = static_cast<void**>(id->table)[0x1f8 / sizeof(void*)];
        id->generation = GameThreadDispatcher::Instance().WorldGeneration();
        return TickCodePointer(id->post);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool RepIsQuarantined(const RepIdentity& id) noexcept {
    const auto key = reinterpret_cast<std::uintptr_t>(id.object);
    auto& row = gRepNotifyQuarantine[(key >> 4) % 1024];
    return row.actor.load(std::memory_order_acquire) == key &&
        row.index.load(std::memory_order_relaxed) == id.index &&
        row.serial.load(std::memory_order_relaxed) == id.serial &&
        row.generation.load(std::memory_order_relaxed) == id.generation;
}
void QuarantineRep(const RepIdentity& id) noexcept {
    if (!id.object || id.index < 0) return;
    const auto key = reinterpret_cast<std::uintptr_t>(id.object);
    auto& row = gRepNotifyQuarantine[(key >> 4) % 1024];
    row.actor.store(0, std::memory_order_release);
    row.index.store(id.index, std::memory_order_relaxed);
    row.serial.store(id.serial, std::memory_order_relaxed);
    row.generation.store(id.generation, std::memory_order_relaxed);
    row.actor.store(key, std::memory_order_release);
}
void ReportRepFault(const RepIdentity& id, const char* reason, const CrashGuard::Snapshot* snapshot = nullptr) noexcept {
    const auto now = GetTickCount64();
    auto next = gNextRepNotifyReport.load(std::memory_order_relaxed);
    if (now < next || !gNextRepNotifyReport.compare_exchange_strong(next, now + 2000)) return;
    LogWarning("[NativeRepNotifyGuard] %s object=%p class=%p index=%d serial=%d table=%p PostRepNotifies=%p world=%llu.",
        reason, id.object, id.type, id.index, id.serial, id.table, id.post,
        static_cast<unsigned long long>(id.generation));
    if (snapshot) (void)CrashGuard::Instance().WriteReportNamed("FObjectReplicator::CallRepNotifies", true,
        *snapshot, "FObjectReplicator::CallRepNotifies");
}

SDK::UObject* RepObject(void* replicator) noexcept {
    __try { return replicator ? *reinterpret_cast<SDK::UObject**>(static_cast<unsigned char*>(replicator) + 0x48) : nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void RunGuardedRepNotifies(void* replicator, bool skipQueued) noexcept {
    RepIdentity before{}, after{};
    // Do not reimplement FObjectReplicator::CallRepNotifies here.  The
    // shipping function owns the RepLayout shadow buffers, notify queue,
    // driver/channel skip rules, CSV scope and PostRepNotifies ordering.  The
    // previous guard duplicated those internals and could leave the engine in
    // a partially consumed replication state when a callback changed world
    // or object lifetime.  We now use the original MinHook trampoline as the
    // single implementation and only add an outer SEH/quarantine boundary.
    // No registry scans, allocation, IPC or UObject name formatting per call.
    auto* object = RepObject(replicator);
    if (object && ReadRepIdentity(object, &before) && RepIsQuarantined(before)) return;
    const auto original = gRepNotifyTrampoline;
    if (!original) return;
    __try {
        original(replicator, skipQueued);
    } __except (TickExceptionFilter(GetExceptionInformation())) {
        const auto snapshot = CrashGuard::ConsumeThreadSnapshot();
        if (object && ReadRepIdentity(object, &after)) {
            QuarantineRep(after);
            ReportRepFault(after, "original FObjectReplicator::CallRepNotifies fault quarantined", &snapshot);
        } else {
            ReportRepFault(before, "original FObjectReplicator::CallRepNotifies fault with invalid object", &snapshot);
        }
    }
}

void __fastcall GuardedRepNotifies(void* replicator, bool skipQueued) noexcept {
    const auto saved = CrashDetector::SaveSafeState();
    CrashDetector::GetInsideSafeCallFlag() = true;
    // Keep the engine's entire RepNotify implementation as the protected
    // native boundary; nested ProcessEvent faults unwind to this boundary.
    CrashDetector::Get().SetSafeCallScope("FObjectReplicator::CallRepNotifies original", true);
    __try { RunGuardedRepNotifies(replicator, skipQueued); }
    __finally { CrashDetector::RestoreSafeState(saved); }
}

// Filled with the exact body from the verified installed game binary.
static const unsigned char kRepNotifyFingerprint[] = {
    0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x6c,0x24,0x18,0x57,0x48,0x83,0xec,0x20,0x48,
    0x8b,0xf9,0x0f,0xb6,0xea,0x48,0x8d,0x0d,0x1c,0x2c,0x74,0x01,0xe8,0x8f,0x44,0x6f,
    0xfe,0x48,0x8b,0x5f,0x48,0x48,0x85,0xdb,0x0f,0x84,0xe1,0x00,0x00,0x00,0x8b,0x43,
    0x0c,0x48,0x89,0x74,0x24,0x30,0x33,0xf6,0x3b,0x05,0x36,0x75,0x3b,0x02,0x7d,0x2a,
    0x99,0x0f,0xb7,0xd2,0x03,0xc2,0x8b,0xc8,0x0f,0xb7,0xc0,0x2b,0xc2,0x48,0x98,0xc1,
    0xf9,0x10,0x48,0x63,0xc9,0x48,0x8d,0x14,0x40,0x48,0x8b,0x05,0x00,0x75,0x3b,0x02,
    0x48,0x8b,0x0c,0xc8,0x48,0x8d,0x04,0xd1,0xeb,0x03,0x48,0x8b,0xc6,0xf7,0x40,0x08,
    0x00,0x00,0x00,0x20,0x0f,0x85,0x90,0x00,0x00,0x00,0x48,0x8b,0x4f,0x50,0x48,0x85,
    0xc9,0x74,0x16,0x48,0x8b,0x49,0x58,0x48,0x85,0xc9,0x74,0x0d,0x48,0x8b,0x01,0xff,
    0x90,0xb0,0x03,0x00,0x00,0x84,0xc0,0x75,0x71,0x40,0x84,0xed,0x74,0x11,0x48,0x8b,
    0x47,0x58,0x48,0x85,0xc0,0x74,0x08,0x39,0xb0,0xf8,0x00,0x00,0x00,0x7f,0x5b,0x48,
    0x8b,0x57,0x30,0x4c,0x8b,0xc3,0x48,0x8b,0x4f,0x20,0x48,0x8b,0x12,0xe8,0x1e,0x72,
    0x32,0x00,0x8b,0x43,0x0c,0x3b,0x05,0xa9,0x74,0x3b,0x02,0x7d,0x28,0x99,0x0f,0xb7,
    0xd2,0x03,0xc2,0x8b,0xc8,0x0f,0xb7,0xc0,0x2b,0xc2,0x48,0x98,0xc1,0xf9,0x10,0x48,
    0x63,0xc9,0x48,0x8d,0x14,0x40,0x48,0x8b,0x05,0x73,0x74,0x3b,0x02,0x48,0x8b,0x0c,
    0xc8,0x48,0x8d,0x34,0xd1,0xf7,0x46,0x08,0x00,0x00,0x00,0x20,0x75,0x0c,0x48,0x8b,
    0x03,0x48,0x8b,0xcb,0xff,0x90,0xf8,0x01,0x00,0x00,0x48,0x8b,0x74,0x24,0x30,0x48,
    0x8d,0x0d,0x22,0x2b,0x74,0x01,0x48,0x8b,0x5c,0x24,0x38,0x48,0x8b,0x6c,0x24,0x40,
    0x48,0x83,0xc4,0x20,0x5f,0xe9,0x46,0x83,0x6f,0xfe
};
bool AttestRepNotify(void** result) noexcept {
    __try {
        const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        constexpr std::size_t rva = 0x2d9e2d0;
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
            nt->OptionalHeader.SizeOfImage < rva + sizeof(kRepNotifyFingerprint)) return false;
        if (std::memcmp(reinterpret_cast<const void*>(base + rva), kRepNotifyFingerprint,
                sizeof(kRepNotifyFingerprint))) return false;
        DWORD64 image = 0;
        auto* unwind = RtlLookupFunctionEntry(base + rva, &image, nullptr);
        if (!unwind || image != base || unwind->BeginAddress != rva) return false;
        *result = reinterpret_cast<void*>(base + rva);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

bool CrashDetector::InstallRepNotifyGuard() noexcept {
    if (gRepNotifyEnabled.load(std::memory_order_acquire)) return true;
    void* target = nullptr;
    if (!AttestRepNotify(&target)) {
        LogWarning("[NativeRepNotifyGuard] Engine body did not match; no replication patch installed.");
        return false;
    }
    LPVOID original = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&GuardedRepNotifies), &original) != MH_OK || !original) return false;
    HMODULE retained = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&GuardedRepNotifies), &retained)) { MH_RemoveHook(target); return false; }
    gRepNotifyTrampoline = reinterpret_cast<RepNotifyEntry>(original);
    gRepNotifyTarget = target;
    const auto status = MH_EnableHook(target);
    if (status != MH_OK && status != MH_ERROR_ENABLED) { MH_RemoveHook(target); return false; }
    gRepNotifyEnabled.store(true, std::memory_order_release);
    LogInfo("[NativeRepNotifyGuard] FObjectReplicator::CallRepNotifies active: target=%p; original engine implementation retained with outer SEH and per-lifetime fault quarantine.", target);
    return true;
}
void CrashDetector::DisableRepNotifyGuard() noexcept {
    if (!gRepNotifyEnabled.exchange(false, std::memory_order_acq_rel)) return;
    if (gRepNotifyTarget) MH_DisableHook(gRepNotifyTarget);
    // Retain code/trampoline through process exit, just like ActorTickGuard.
}
