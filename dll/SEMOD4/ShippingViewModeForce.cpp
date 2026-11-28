#include "ShippingViewModeForce.h"

#include "Console.h"
#include "MinHook.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string_view>
#include <vector>

namespace semod::shipping_view_mode {
namespace {

using AllowDebugViewmodesFn = bool(__fastcall*)();

std::once_flag gInstallOnce;
std::atomic<bool> gInstalled{false};
std::string gInstallError;
AllowDebugViewmodesFn gOriginalAllowDebugViewmodes = nullptr;

bool __fastcall AlwaysAllowDebugViewmodes() noexcept {
    return true;
}

struct ImageSection final {
    std::uint8_t* begin = nullptr;
    std::size_t size = 0;

    bool Contains(const void* value) const noexcept {
        const auto address = reinterpret_cast<std::uintptr_t>(value);
        const auto first = reinterpret_cast<std::uintptr_t>(begin);
        return begin && address >= first && address < first + size;
    }
};

bool ReadImageSections(ImageSection* text, ImageSection* readOnly) noexcept {
    if (!text || !readOnly) return false;
    HMODULE module = GetModuleHandleW(nullptr);
    if (!module) return false;
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        char name[9]{};
        std::memcpy(name, section->Name, 8);
        ImageSection current{
            base + section->VirtualAddress,
            static_cast<std::size_t>(std::max(
                section->Misc.VirtualSize, section->SizeOfRawData))};
        if (std::strcmp(name, ".text") == 0) *text = current;
        if (std::strcmp(name, ".rdata") == 0) *readOnly = current;
    }
    return text->begin && text->size && readOnly->begin && readOnly->size;
}

std::vector<std::uint8_t*> FindWideNeedles(
    const ImageSection& section,
    std::wstring_view needle) {
    std::vector<std::uint8_t*> matches;
    if (!section.begin || needle.empty()) return matches;
    const std::size_t byteCount = needle.size() * sizeof(wchar_t);
    if (byteCount > section.size) return matches;
    for (std::size_t offset = 0; offset + byteCount <= section.size; offset += 2) {
        if (std::memcmp(section.begin + offset, needle.data(), byteCount) == 0) {
            matches.push_back(section.begin + offset);
        }
    }
    return matches;
}

std::vector<std::uint8_t*> FindRipRelativeLeaReferences(
    const ImageSection& text,
    const void* target) {
    std::vector<std::uint8_t*> references;
    const auto targetAddress = reinterpret_cast<std::uintptr_t>(target);
    for (std::size_t offset = 0; offset + 7 <= text.size; ++offset) {
        std::uint8_t* instruction = text.begin + offset;
        const std::uint8_t rex = instruction[0];
        const std::uint8_t modRm = instruction[2];
        if ((rex & 0xF0u) != 0x40u || instruction[1] != 0x8Du ||
            (modRm & 0xC7u) != 0x05u) {
            continue;
        }
        std::int32_t displacement = 0;
        std::memcpy(&displacement, instruction + 3, sizeof(displacement));
        const auto resolved = reinterpret_cast<std::uintptr_t>(instruction + 7) +
            static_cast<std::intptr_t>(displacement);
        if (resolved == targetAddress) references.push_back(instruction);
    }
    return references;
}

bool HasBoolTestAndBranch(
    const std::uint8_t* afterCall,
    const std::uint8_t* beforeStringReference) noexcept {
    const std::uint8_t* end = std::min(afterCall + 24, beforeStringReference);
    for (const std::uint8_t* cursor = afterCall; cursor + 2 <= end; ++cursor) {
        if (cursor[0] != 0x84 || cursor[1] != 0xC0) continue; // test al, al
        const std::uint8_t* branch = cursor + 2;
        if (branch < end && (branch[0] == 0x74 || branch[0] == 0x75)) return true;
        if (branch + 1 < end && branch[0] == 0x0F &&
            (branch[1] == 0x84 || branch[1] == 0x85)) return true;
    }
    return false;
}

void* FindAllowDebugViewmodes(
    const ImageSection& text,
    const ImageSection& readOnly) {
    static constexpr std::wstring_view kPhrases[] = {
        L"Debug viewmodes not allowed",
        L"Debug view modes not allowed",
    };
    for (const auto phrase : kPhrases) {
        const auto strings = FindWideNeedles(readOnly, phrase);
        for (std::uint8_t* stringAddress : strings) {
            const auto references = FindRipRelativeLeaReferences(text, stringAddress);
            for (std::uint8_t* reference : references) {
                const std::size_t maximumBack = static_cast<std::size_t>(
                    reference - text.begin);
                const std::size_t back = std::min<std::size_t>(maximumBack, 128);
                std::uint8_t* scanBegin = reference - back;
                // Walk backwards so the closest bool-returning call wins.
                for (std::uint8_t* cursor = reference; cursor > scanBegin;) {
                    --cursor;
                    if (*cursor != 0xE8 || cursor + 5 > reference) continue;
                    if (!HasBoolTestAndBranch(cursor + 5, reference)) continue;
                    std::int32_t relative = 0;
                    std::memcpy(&relative, cursor + 1, sizeof(relative));
                    std::uint8_t* target = cursor + 5 + relative;
                    if (text.Contains(target)) return target;
                }
            }
        }
    }
    return nullptr;
}

void Install() noexcept {
    ImageSection text{};
    ImageSection readOnly{};
    if (!ReadImageSections(&text, &readOnly)) {
        gInstallError = "main_module_pe_sections_not_found";
        return;
    }
    void* target = FindAllowDebugViewmodes(text, readOnly);
    if (!target) {
        gInstallError = "AllowDebugViewmodes_signature_not_found";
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
        reinterpret_cast<void*>(&AlwaysAllowDebugViewmodes),
        reinterpret_cast<void**>(&gOriginalAllowDebugViewmodes));
    if (status != MH_OK && status != MH_ERROR_ALREADY_CREATED) {
        gInstallError = std::string("AllowDebugViewmodes_hook_create_failed: ") +
            MH_StatusToString(status);
        return;
    }
    status = MH_EnableHook(target);
    if (status != MH_OK && status != MH_ERROR_ENABLED) {
        gInstallError = std::string("AllowDebugViewmodes_hook_enable_failed: ") +
            MH_StatusToString(status);
        return;
    }
    gInstalled.store(true, std::memory_order_release);
    LogInfo("Installed UE4 shipping AllowDebugViewmodes override at %p.", target);
}

} // namespace

bool EnsureDebugViewModesAllowed(std::string* error) noexcept {
    std::call_once(gInstallOnce, Install);
    const bool installed = gInstalled.load(std::memory_order_acquire);
    if (!installed && error) *error = gInstallError;
    return installed;
}

bool IsDebugViewModeOverrideInstalled() noexcept {
    return gInstalled.load(std::memory_order_acquire);
}

} // namespace semod::shipping_view_mode
