// Included only by CrashDetector.cpp. One attested UE4.27.2 Niagara boolean
// query may dispatch through a stale controller vtable. Do not generalize
// this continuation to other virtual calls, or to faults inside the getter.
namespace {
constexpr std::uintptr_t kViewBegin = 0xa4c570, kViewEnd = 0xa4cfd7;
constexpr std::uintptr_t kViewSequence = 0xa4c79b, kViewReturn = 0xa4c7bb;
constexpr DWORD kViewImageSize = 0x57bb000, kViewTimestamp = 1793301287;
static const unsigned char kPlayerViewFingerprint[] = {
    0x48,0x8b,0xf8,0x48,0x85,0xc0,0x74,0x61,0xf6,0x80,0x94,0x02,0x00,0x00,0x02,0x74,
    0x58,0x48,0x8b,0x08,0x48,0x8b,0x91,0xc8,0x06,0x00,0x00,0x48,0x8b,0xc8,0xff,0xd2,
    0x84,0xc0,0x74,0x45,0x48,0x8d,0x9e,0x00,0x04,0x00,0x00,0x4c,0x63,0x73,0x68,0x41,
    0x8d,0x46,0x01,0x89,0x43,0x68,0x3b,0x43,0x6c,0x7e,0x0b,0x41,0x8b,0xd6,0x48,0x8b,
    0xcb,0xe8,0xcf,0xcd,0xff,0xff,0x48,0x8b,0x43,0x60,0x4b,0x8d,0x0c,0x76,0x48,0x85,
    0xc0,0x4c,0x8d,0x45,0xb8,0x48,0x0f,0x45,0xd8,0x48,0x8b,0x07,0x48,0x8d,0x14,0x8b,
    0x48,0x8b,0xcf,0xff,0x90,0x18,0x07,0x00,0x00,0x8b,0x44,0x24,0x38,0xff,0xc0,0x89,
    0x44,0x24,0x38,0xe9,0x63,0xff,0xff,0xff
};
std::atomic<std::uintptr_t> gPlayerViewBase{0};
std::atomic<bool> gPlayerViewEnabled{false};
PVOID gPlayerViewVeh = nullptr;
std::atomic<unsigned long long> gPlayerViewRecoveries{0};
std::atomic<std::uintptr_t> gPlayerViewLastObject{0}, gPlayerViewLastTarget{0};
std::atomic<unsigned long long> gPlayerViewReported{0};
thread_local bool gInPlayerViewHandler = false;

// Enter with the original getter's Win64 call frame, then return normally.
// In particular, do not pop RSP / jump to a fabricated return continuation:
// a real RET also balances an enabled hardware shadow stack.
__declspec(noinline) bool __fastcall InvalidPlayerViewQuery(const void*) noexcept {
    return false;
}

bool AttestPlayerViewImage(std::uintptr_t base) noexcept {
    __try {
        if (!base) return false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < sizeof(*dos) ||
            dos->e_lfanew > 0x100000) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
            nt->FileHeader.TimeDateStamp != kViewTimestamp ||
            nt->OptionalHeader.SizeOfImage != kViewImageSize ||
            nt->FileHeader.NumberOfSections > 96) return false;
        bool code = false;
        const auto* sections = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            const auto& s = sections[i];
            if ((s.Characteristics & IMAGE_SCN_MEM_EXECUTE) && s.VirtualAddress <= kViewBegin &&
                static_cast<std::uint64_t>(s.VirtualAddress) + s.Misc.VirtualSize >= kViewEnd) code = true;
        }
        if (!code || std::memcmp(reinterpret_cast<const void*>(base + kViewSequence),
                kPlayerViewFingerprint, sizeof(kPlayerViewFingerprint))) return false;
        DWORD64 image = 0;
        const auto* unwind = RtlLookupFunctionEntry(base + kViewReturn, &image, nullptr);
        return unwind && image == base && unwind->BeginAddress == kViewBegin && unwind->EndAddress == kViewEnd;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool ViewTargetExecutable(std::uintptr_t address) noexcept {
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &memory, sizeof(memory))) return false;
    if (memory.State != MEM_COMMIT) return false;
    const auto protection = memory.Protect & 0xff;
    return protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}

bool RecoverPlayerViewQuery(EXCEPTION_POINTERS* info) noexcept {
    if (!gPlayerViewEnabled.load(std::memory_order_acquire) || gInPlayerViewHandler) return false;
    bool recovered = false;
    gInPlayerViewHandler = true;
    __try {
        __try {
            if (!info || !info->ExceptionRecord || !info->ContextRecord) __leave;
            const auto* record = info->ExceptionRecord;
            auto* context = info->ContextRecord;
            if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->ExceptionFlags != 0 ||
                record->NumberParameters < 2 || record->ExceptionInformation[0] != 8) __leave;
            const auto target = static_cast<std::uintptr_t>(record->ExceptionInformation[1]);
            if (context->Rip != target || context->Rdx != target ||
                reinterpret_cast<std::uintptr_t>(record->ExceptionAddress) != target ||
                ViewTargetExecutable(target)) __leave;
            // RAX/RCX/RDI are the controller, not the vtable. Do not follow
            // that already suspect object in a first-chance exception handler.
            if (context->Rax < 0x10000 || (context->Rax & 7) || context->Rax > 0x7fffffffffff ||
                context->Rax != context->Rcx || context->Rax != context->Rdi || (context->Rsp & 15) != 8) __leave;
            const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
            const auto low = reinterpret_cast<std::uintptr_t>(tib->StackLimit);
            const auto high = reinterpret_cast<std::uintptr_t>(tib->StackBase);
            if (context->Rsp < low || context->Rsp >= high || sizeof(std::uintptr_t) > high - context->Rsp) __leave;
            const auto base = gPlayerViewBase.load(std::memory_order_acquire);
            if (!base || *reinterpret_cast<const std::uintptr_t*>(context->Rsp) != base + kViewReturn ||
                std::memcmp(reinterpret_cast<const void*>(base + kViewSequence),
                    kPlayerViewFingerprint, sizeof(kPlayerViewFingerprint))) __leave;
            // Exactly `call rdx` -> `test al,al; je next_controller`.
            // No getter instruction ran, no CachedPlayerViewLocations element
            // has been allocated, no nonvolatile register/FP state was changed.
            // The real Niagara loop advances its own iterator on the false arm.
            context->Rip = reinterpret_cast<DWORD64>(&InvalidPlayerViewQuery);
            gPlayerViewLastObject.store(context->Rcx, std::memory_order_relaxed);
            gPlayerViewLastTarget.store(target, std::memory_order_relaxed);
            gPlayerViewRecoveries.fetch_add(1, std::memory_order_release);
            recovered = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { recovered = false; }
    } __finally { gInPlayerViewHandler = false; }
    return recovered;
}

LONG WINAPI PlayerViewExceptionHandler(EXCEPTION_POINTERS* info) noexcept {
    return RecoverPlayerViewQuery(info) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

bool ActivatePlayerViewGuard(std::uintptr_t base, AddVectoredExceptionHandlerFunction add) noexcept {
    if (gPlayerViewEnabled.load(std::memory_order_acquire)) return true;
    if (!AttestPlayerViewImage(base)) {
        LogWarning("[PlayerViewGuard] Niagara query fingerprint mismatch; no continuation installed.");
        return false;
    }
    HMODULE retained = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&PlayerViewExceptionHandler), &retained)) return false;
    gPlayerViewBase.store(base, std::memory_order_release);
    // Register our own real OS handler: UE's VEH may already exist before
    // injection. Hooking only future AddVEH registrations cannot cover it.
    gPlayerViewVeh = add ? add(1, &PlayerViewExceptionHandler) : nullptr;
    if (!gPlayerViewVeh) return false;
    gPlayerViewEnabled.store(true, std::memory_order_release);
    LogInfo("[PlayerViewGuard] Attested Niagara IsLocalPlayerController query active (return RVA=0xA4C7BB); independent VEH registered.");
    return true;
}
} // namespace

bool CrashDetector::InstallPlayerViewGuard() noexcept {
    const auto add = gOriginalAddVectoredExceptionHandler ? gOriginalAddVectoredExceptionHandler : &AddVectoredExceptionHandler;
    return ActivatePlayerViewGuard(reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)), add);
}

void CrashDetector::DisablePlayerViewGuard() noexcept {
    gPlayerViewEnabled.store(false, std::memory_order_release);
    if (gPlayerViewVeh) { RemoveVectoredExceptionHandler(gPlayerViewVeh); gPlayerViewVeh = nullptr; }
    // Pinned module + retained immutable base keep an in-flight callback valid.
}

void CrashDetector::FlushDeferredGuardReports() noexcept {
    FlushAllocatorGuardReports();
    const auto count = gPlayerViewRecoveries.load(std::memory_order_acquire);
    auto previous = gPlayerViewReported.load(std::memory_order_relaxed);
    do { if (count <= previous) return; }
    while (!gPlayerViewReported.compare_exchange_weak(previous, count, std::memory_order_relaxed));
    const auto delta = count - previous;
    LogWarning("[PlayerViewGuard] invalid controller view query returned false: total=%llu since_report=%llu latest_object=%p latest_target=%p; initial memory corruption remains unproven.",
        count, delta, reinterpret_cast<void*>(gPlayerViewLastObject.load(std::memory_order_relaxed)),
        reinterpret_cast<void*>(gPlayerViewLastTarget.load(std::memory_order_relaxed)));
}
