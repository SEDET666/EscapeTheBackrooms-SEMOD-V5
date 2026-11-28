#include "MapChangeTransformHook.h"

#include "Console.h"
#include "MinHook.h"

#include "CoreUObject_classes.hpp"
#include "Engine_classes.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace semod::map_change_transform {
namespace {

// UE4.27 source signature used by the supplied research note:
// UWorld::AddToWorld(ULevel*, const FTransform&, bool).
using AddToWorldFn = void(__fastcall*)(
    SDK::UWorld*, SDK::ULevel*, const SDK::FTransform&, bool);

struct ImageView final {
    std::uint8_t* base = nullptr;
    std::size_t imageSize = 0;
    std::uint8_t* text = nullptr;
    std::size_t textSize = 0;
    std::uint8_t* rdata = nullptr;
    std::size_t rdataSize = 0;
    IMAGE_NT_HEADERS64* nt = nullptr;
};

std::once_flag gInstallOnce;
std::atomic<bool> gInstalled{false};
std::atomic<bool> gArmed{false};
std::atomic<std::uint64_t> gArmedRevision{0};
std::atomic<std::uint64_t> gInterceptedRevision{0};
std::mutex gStateMutex;
SDK::UWorld* gTargetWorld = nullptr;
SDK::FName gTargetPackage{};
SDK::FTransform gDesiredTransform{};
std::string gInstallError;
AddToWorldFn gOriginalAddToWorld = nullptr;
void* gAddToWorldTarget = nullptr;

bool ReadImage(ImageView* out) noexcept {
    if (!out) return false;
    HMODULE module = GetModuleHandleW(nullptr);
    if (!module) return false;
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    out->base = base;
    out->imageSize = nt->OptionalHeader.SizeOfImage;
    out->nt = nt;

    IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        char name[9]{};
        std::memcpy(name, section->Name, 8);
        const std::size_t size = static_cast<std::size_t>(std::max(
            section->Misc.VirtualSize, section->SizeOfRawData));
        if (std::strcmp(name, ".text") == 0) {
            out->text = base + section->VirtualAddress;
            out->textSize = size;
        } else if (std::strcmp(name, ".rdata") == 0) {
            out->rdata = base + section->VirtualAddress;
            out->rdataSize = size;
        }
    }
    return out->base && out->text && out->textSize && out->rdata &&
        out->rdataSize && out->nt;
}

bool InText(const ImageView& image, const void* address) noexcept {
    const auto value = reinterpret_cast<std::uintptr_t>(address);
    const auto begin = reinterpret_cast<std::uintptr_t>(image.text);
    return value >= begin && value < begin + image.textSize;
}

void* ResolveConfiguredRva(const ImageView& image) noexcept {
    char buffer[64]{};
    const DWORD chars = GetEnvironmentVariableA(
        "SEMOD_ADD_TO_WORLD_RVA", buffer, static_cast<DWORD>(sizeof(buffer)));
    if (chars == 0 || chars >= sizeof(buffer)) return nullptr;

    std::string_view value(buffer, chars);
    int base = 10;
    if (value.size() > 2 && value[0] == '0' &&
        (value[1] == 'x' || value[1] == 'X')) {
        value.remove_prefix(2);
        base = 16;
    }
    std::uint64_t rva = 0;
    const auto parsed = std::from_chars(
        value.data(), value.data() + value.size(), rva, base);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
        rva == 0 || rva >= image.imageSize) {
        return nullptr;
    }
    void* target = image.base + static_cast<std::size_t>(rva);
    return InText(image, target) ? target : nullptr;
}

std::vector<std::uint8_t*> FindAscii(
    const ImageView& image,
    std::string_view needle) {
    std::vector<std::uint8_t*> result;
    if (needle.empty() || needle.size() > image.rdataSize) return result;
    for (std::size_t i = 0; i + needle.size() <= image.rdataSize; ++i) {
        if (std::memcmp(image.rdata + i, needle.data(), needle.size()) == 0) {
            result.push_back(image.rdata + i);
        }
    }
    return result;
}

std::vector<std::uint8_t*> FindWide(
    const ImageView& image,
    std::wstring_view needle) {
    std::vector<std::uint8_t*> result;
    const std::size_t bytes = needle.size() * sizeof(wchar_t);
    if (needle.empty() || bytes > image.rdataSize) return result;
    for (std::size_t i = 0; i + bytes <= image.rdataSize; i += 2) {
        if (std::memcmp(image.rdata + i, needle.data(), bytes) == 0) {
            result.push_back(image.rdata + i);
        }
    }
    return result;
}

std::vector<std::uint8_t*> FindRipReferences(
    const ImageView& image,
    const void* target) {
    std::vector<std::uint8_t*> refs;
    const auto wanted = reinterpret_cast<std::uintptr_t>(target);
    for (std::size_t i = 0; i + 7 <= image.textSize; ++i) {
        std::uint8_t* p = image.text + i;
        // x64 RIP-relative LEA/MOV. UE's TCHAR/stat/log references use both.
        const bool isLea = p[1] == 0x8D;
        const bool isMov = p[1] == 0x8B;
        if ((p[0] & 0xF0u) != 0x40u || (!isLea && !isMov) ||
            (p[2] & 0xC7u) != 0x05u) {
            continue;
        }
        std::int32_t displacement = 0;
        std::memcpy(&displacement, p + 3, sizeof(displacement));
        const auto resolved = reinterpret_cast<std::uintptr_t>(p + 7) +
            static_cast<std::intptr_t>(displacement);
        if (resolved == wanted) refs.push_back(p);
    }
    return refs;
}

void* RuntimeFunctionStartFor(
    const ImageView& image,
    const void* address) noexcept {
    if (!image.nt || !address) return nullptr;
    const auto rva = static_cast<DWORD>(
        reinterpret_cast<const std::uint8_t*>(address) - image.base);
    const auto& directory = image.nt->OptionalHeader.DataDirectory[
        IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!directory.VirtualAddress || directory.Size < sizeof(RUNTIME_FUNCTION)) {
        return nullptr;
    }
    auto* functions = reinterpret_cast<RUNTIME_FUNCTION*>(
        image.base + directory.VirtualAddress);
    const std::size_t count = directory.Size / sizeof(RUNTIME_FUNCTION);
    for (std::size_t i = 0; i < count; ++i) {
        if (rva >= functions[i].BeginAddress && rva < functions[i].EndAddress) {
            void* start = image.base + functions[i].BeginAddress;
            return InText(image, start) ? start : nullptr;
        }
    }
    return nullptr;
}

void AddCandidatesForNeedle(
    const ImageView& image,
    std::string_view needle,
    std::set<void*>* out) {
    if (!out) return;
    for (std::uint8_t* stringAddress : FindAscii(image, needle)) {
        for (std::uint8_t* ref : FindRipReferences(image, stringAddress)) {
            if (void* start = RuntimeFunctionStartFor(image, ref)) out->insert(start);
        }
    }
}

void AddCandidatesForNeedle(
    const ImageView& image,
    std::wstring_view needle,
    std::set<void*>* out) {
    if (!out) return;
    for (std::uint8_t* stringAddress : FindWide(image, needle)) {
        for (std::uint8_t* ref : FindRipReferences(image, stringAddress)) {
            if (void* start = RuntimeFunctionStartFor(image, ref)) out->insert(start);
        }
    }
}

void* ResolveByEngineText(const ImageView& image) {
    // Exact profiler/log spellings are attempted first.  The generic fallback
    // is accepted only when every AddToWorld reference resolves to one runtime
    // function. Ambiguity fails closed; hooking a guessed Engine function is
    // much worse than disabling MapChange transform injection for that build.
    constexpr std::array<std::string_view, 3> asciiNeedles{
        "UWorld::AddToWorld", "STAT_AddToWorld", "AddToWorld"};
    constexpr std::array<std::wstring_view, 3> wideNeedles{
        L"UWorld::AddToWorld", L"STAT_AddToWorld", L"AddToWorld"};

    for (std::size_t pass = 0; pass < asciiNeedles.size(); ++pass) {
        std::set<void*> candidates;
        AddCandidatesForNeedle(image, asciiNeedles[pass], &candidates);
        AddCandidatesForNeedle(image, wideNeedles[pass], &candidates);
        if (candidates.size() == 1) return *candidates.begin();
        if (pass < 2 && !candidates.empty()) return nullptr;
    }
    return nullptr;
}

SDK::FName OutermostPackageName(SDK::ULevel* level) noexcept {
    if (!level) return {};
    SDK::UObject* object = level;
    // UObject outer chains for ULevel are short (Level -> World -> Package).
    // Keep a hard limit so corrupted objects can never loop here.
    for (int i = 0; i < 8 && object && object->Outer; ++i) {
        object = object->Outer;
    }
    return object ? object->Name : SDK::FName{};
}

void __fastcall HookedAddToWorld(
    SDK::UWorld* world,
    SDK::ULevel* level,
    const SDK::FTransform& originalTransform,
    bool considerTimeLimit) noexcept {
    AddToWorldFn original = gOriginalAddToWorld;
    if (!original) return;

    SDK::FTransform actual = originalTransform;
    std::uint64_t revision = 0;
    bool replace = false;
    if (gArmed.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(gStateMutex);
        revision = gArmedRevision.load(std::memory_order_relaxed);
        replace = world && level && world == gTargetWorld &&
            OutermostPackageName(level) == gTargetPackage;
        if (replace) actual = gDesiredTransform;
    }

    if (replace) {
        gInterceptedRevision.store(revision, std::memory_order_release);
    }
    original(world, level, actual, considerTimeLimit);
}

void Install() noexcept {
    ImageView image{};
    if (!ReadImage(&image)) {
        gInstallError = "main_module_pe_sections_not_found";
        return;
    }

    void* target = ResolveConfiguredRva(image);
    if (!target) target = ResolveByEngineText(image);
    if (!target) {
        gInstallError =
            "UWorld::AddToWorld_not_resolved; set SEMOD_ADD_TO_WORLD_RVA for this game build";
        return;
    }

    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) {
        gInstallError = std::string("minhook_initialize_failed: ") +
            MH_StatusToString(initialized);
        return;
    }
    MH_STATUS status = MH_CreateHook(
        target,
        reinterpret_cast<void*>(&HookedAddToWorld),
        reinterpret_cast<void**>(&gOriginalAddToWorld));
    if (status != MH_OK && status != MH_ERROR_ALREADY_CREATED) {
        gInstallError = std::string("AddToWorld_hook_create_failed: ") +
            MH_StatusToString(status);
        return;
    }
    status = MH_EnableHook(target);
    if (status != MH_OK && status != MH_ERROR_ENABLED) {
        gInstallError = std::string("AddToWorld_hook_enable_failed: ") +
            MH_StatusToString(status);
        return;
    }

    gAddToWorldTarget = target;
    gInstalled.store(true, std::memory_order_release);
    gInstallError.clear();
    LogInfo("MapChange AddToWorld transform hook installed at %p.", target);
}

} // namespace

bool EnsureAddToWorldHook(std::string* error) noexcept {
    std::call_once(gInstallOnce, Install);
    const bool ok = gInstalled.load(std::memory_order_acquire);
    if (!ok && error) *error = gInstallError;
    return ok;
}

void Arm(
    SDK::UWorld* world,
    const SDK::FName& targetPackage,
    const SDK::FTransform& desiredTransform,
    std::uint64_t revision) noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gTargetWorld = world;
    gTargetPackage = targetPackage;
    gDesiredTransform = desiredTransform;
    gArmedRevision.store(revision, std::memory_order_relaxed);
    gInterceptedRevision.store(0, std::memory_order_release);
    gArmed.store(world != nullptr && revision != 0, std::memory_order_release);
}

void Disarm() noexcept {
    gArmed.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(gStateMutex);
    gTargetWorld = nullptr;
    gTargetPackage = {};
    gDesiredTransform = {};
    gArmedRevision.store(0, std::memory_order_relaxed);
}

bool IsHookInstalled() noexcept {
    return gInstalled.load(std::memory_order_acquire);
}

bool IsArmed() noexcept {
    return gArmed.load(std::memory_order_acquire);
}

bool WasIntercepted(std::uint64_t revision) noexcept {
    return revision != 0 &&
        gInterceptedRevision.load(std::memory_order_acquire) == revision;
}

std::uint64_t LastInterceptedRevision() noexcept {
    return gInterceptedRevision.load(std::memory_order_acquire);
}

std::string LastError() {
    std::lock_guard<std::mutex> lock(gStateMutex);
    return gInstallError;
}

} // namespace semod::map_change_transform
