#include "EosDeviceIdProfileHook.h"

#include <algorithm>
#include <cctype>
#include <cwchar>
#include <cstring>

namespace semod::eos_lobby {

namespace
{
    constexpr size_t kMaxProfileLength = 48;
    constexpr wchar_t kProfilePrefix[] = L"SEMOD/";
    constexpr wchar_t kProfileSeparator[] = L"/";

    bool IsAsciiProfileCharacter(unsigned char character)
    {
        return character < 0x80 &&
               (std::isalnum(character) != 0 || character == '_' ||
                character == '-');
    }

    std::wstring WidenAscii(const std::string& value)
    {
        std::wstring result;
        result.reserve(value.size());
        for (const unsigned char character : value)
            result.push_back(static_cast<wchar_t>(character));
        return result;
    }

    std::string CanonicalProfile(const std::string& value)
    {
        std::string result = value;
        std::transform(result.begin(), result.end(), result.begin(),
                       [](unsigned char character)
                       {
                           return static_cast<char>(std::tolower(character));
                       });
        return result;
    }

    bool IsAdvapi32Import(const char* moduleName)
    {
        if (!moduleName)
            return false;

        // Import names are normally "ADVAPI32.dll", but compare without
        // depending on case or the optional .dll suffix.
        std::string normalized(moduleName);
        std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                       [](unsigned char character)
                       {
                           return static_cast<char>(std::tolower(character));
                       });
        return normalized == "advapi32.dll" || normalized == "advapi32";
    }

    const char* ImportName(const uint8_t* moduleBase,
                           const IMAGE_THUNK_DATA* originalThunk)
    {
        if (!moduleBase || !originalThunk ||
            IMAGE_SNAP_BY_ORDINAL(originalThunk->u1.Ordinal))
        {
            return nullptr;
        }

        const auto* importByName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
            moduleBase + originalThunk->u1.AddressOfData);
        return importByName
            ? reinterpret_cast<const char*>(importByName->Name)
            : nullptr;
    }

    bool SameImportName(const char* actual, const char* expected)
    {
        return actual && expected && std::strcmp(actual, expected) == 0;
    }
}

std::atomic<EosDeviceIdProfileHook*> EosDeviceIdProfileHook::s_active{ nullptr };

EosDeviceIdProfileHook::~EosDeviceIdProfileHook()
{
    Uninstall();
}

bool EosDeviceIdProfileHook::IsValidProfile(const std::string& profile,
                                         std::string* error)
{
    auto fail = [error](const char* message)
    {
        if (error)
            *error = message;
        return false;
    };

    if (profile.empty())
        return fail("profile name cannot be empty");
    if (profile.size() > kMaxProfileLength)
        return fail("profile name is too long (maximum 48 ASCII characters)");
    const unsigned char firstCharacter =
        static_cast<unsigned char>(profile.front());
    if (firstCharacter >= 0x80 ||
        std::isalnum(firstCharacter) == 0)
        return fail("profile name must start with a letter or digit");
    for (const unsigned char character : profile)
    {
        if (!IsAsciiProfileCharacter(character))
            return fail("profile name may contain only letters, digits, '-' and '_'");
    }
    return true;
}

bool EosDeviceIdProfileHook::Install(HMODULE module, const std::string& profile,
                                  std::string& error)
{
    error.clear();
    if (profile.empty())
        return true;
    if (!module)
    {
        error = "EOS SDK module is null";
        return false;
    }
    if (!IsValidProfile(profile, &error))
        return false;
    const std::string profileKey = CanonicalProfile(profile);
    if (m_installed)
    {
        if (m_module == module && m_profile == profileKey)
            return true;
        error = "a different Device ID profile is already installed";
        return false;
    }

    const std::wstring mutexName = L"Local\\SEMOD-EOS-DeviceId-" +
                                   WidenAscii(profileKey);
    SetLastError(ERROR_SUCCESS);
    m_profileMutex = CreateMutexW(nullptr, TRUE, mutexName.c_str());
    if (!m_profileMutex)
    {
        error = "could not reserve the Device ID profile (" +
                std::to_string(GetLastError()) + ")";
        return false;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(m_profileMutex);
        m_profileMutex = nullptr;
        error = "profile is already used by another SEMOD process";
        return false;
    }

    EosDeviceIdProfileHook* expected = nullptr;
    if (!s_active.compare_exchange_strong(expected, this,
                                          std::memory_order_acq_rel,
                                          std::memory_order_acquire))
    {
        ReleaseMutex(m_profileMutex);
        CloseHandle(m_profileMutex);
        m_profileMutex = nullptr;
        error = "another SEMOD EOS profile hook is already active in this process";
        return false;
    }

    m_module = module;
    m_profile = profileKey;
    m_profilePrefix = std::wstring(kProfilePrefix) + WidenAscii(profileKey) +
                      kProfileSeparator;

    if (!PatchModuleImports(module, error))
    {
        RestorePatches();
        m_module = nullptr;
        m_profile.clear();
        m_profilePrefix.clear();
        s_active.store(nullptr, std::memory_order_release);
        if (m_profileMutex)
        {
            ReleaseMutex(m_profileMutex);
            CloseHandle(m_profileMutex);
            m_profileMutex = nullptr;
        }
        return false;
    }

    m_installed = true;
    return true;
}

void EosDeviceIdProfileHook::Uninstall()
{
    if (!m_installed && m_patches.empty())
    {
        if (s_active.load(std::memory_order_acquire) == this)
            s_active.store(nullptr, std::memory_order_release);
        if (m_profileMutex)
        {
            ReleaseMutex(m_profileMutex);
            CloseHandle(m_profileMutex);
            m_profileMutex = nullptr;
        }
        return;
    }

    // EOS is shut down by EPProxyManager before this method is called. Restore
    // the original IAT entries before the module can be unloaded.
    RestorePatches();
    m_installed = false;
    if (s_active.load(std::memory_order_acquire) == this)
        s_active.store(nullptr, std::memory_order_release);
    m_module = nullptr;
    m_profile.clear();
    m_profilePrefix.clear();
    m_credReadW = nullptr;
    m_credWriteW = nullptr;
    m_credDeleteW = nullptr;
    if (m_profileMutex)
    {
        ReleaseMutex(m_profileMutex);
        CloseHandle(m_profileMutex);
        m_profileMutex = nullptr;
    }
}

bool EosDeviceIdProfileHook::PatchSlot(ULONG_PTR* slot, ULONG_PTR replacement,
                                    std::string& error)
{
    if (!slot)
    {
        error = "invalid EOS import slot";
        return false;
    }

    const ULONG_PTR current = *slot;
    if (current == replacement)
    {
        error = "EOS import slot is already redirected to the profile hook";
        return false;
    }

    DWORD oldProtect = 0;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &oldProtect))
    {
        error = "VirtualProtect failed while patching EOS imports (" +
                std::to_string(GetLastError()) + ")";
        return false;
    }

    m_patches.push_back({ slot, current });
    *slot = replacement;
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(*slot));

    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(*slot), oldProtect, &ignored);
    return true;
}

void EosDeviceIdProfileHook::RestorePatches()
{
    for (auto it = m_patches.rbegin(); it != m_patches.rend(); ++it)
    {
        if (!it->Slot)
            continue;
        DWORD oldProtect = 0;
        if (VirtualProtect(it->Slot, sizeof(*it->Slot), PAGE_READWRITE,
                           &oldProtect))
        {
            *it->Slot = it->Original;
            FlushInstructionCache(GetCurrentProcess(), it->Slot,
                                  sizeof(*it->Slot));
            DWORD ignored = 0;
            VirtualProtect(it->Slot, sizeof(*it->Slot), oldProtect, &ignored);
        }
    }
    m_patches.clear();
}

bool EosDeviceIdProfileHook::PatchModuleImports(HMODULE module, std::string& error)
{
    auto* base = reinterpret_cast<uint8_t*>(module);
    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (!dosHeader || dosHeader->e_magic != IMAGE_DOS_SIGNATURE ||
        dosHeader->e_lfanew <= 0)
    {
        error = "EOS SDK has an invalid DOS header";
        return false;
    }

    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        base + dosHeader->e_lfanew);
    if (!ntHeaders || ntHeaders->Signature != IMAGE_NT_SIGNATURE)
    {
        error = "EOS SDK has an invalid PE header";
        return false;
    }

    const IMAGE_DATA_DIRECTORY& importDirectory =
        ntHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (importDirectory.VirtualAddress == 0 || importDirectory.Size == 0)
    {
        error = "EOS SDK has no import directory";
        return false;
    }

    auto* descriptors = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(
        base + importDirectory.VirtualAddress);
    bool foundRead = false;
    bool foundWrite = false;
    bool foundDelete = false;

    // The import directory is terminated by a zero descriptor. The size check
    // prevents a malformed third-party DLL from making this loop unbounded.
    const size_t maxDescriptors = importDirectory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    for (size_t descriptorIndex = 0; descriptorIndex < maxDescriptors;
         ++descriptorIndex)
    {
        const IMAGE_IMPORT_DESCRIPTOR& descriptor = descriptors[descriptorIndex];
        if (descriptor.Name == 0)
            break;
        const char* moduleName = reinterpret_cast<const char*>(
            base + descriptor.Name);
        if (!IsAdvapi32Import(moduleName))
            continue;

        if (descriptor.FirstThunk == 0)
            continue;

        auto* firstThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
            base + descriptor.FirstThunk);
        const auto* originalThunk = descriptor.OriginalFirstThunk != 0
            ? reinterpret_cast<const IMAGE_THUNK_DATA*>(
                  base + descriptor.OriginalFirstThunk)
            : nullptr;
        if (!firstThunk)
            continue;

        HMODULE advapiModule = GetModuleHandleW(L"advapi32.dll");
        const ULONG_PTR nativeRead = advapiModule
            ? reinterpret_cast<ULONG_PTR>(GetProcAddress(advapiModule, "CredReadW"))
            : 0;
        const ULONG_PTR nativeWrite = advapiModule
            ? reinterpret_cast<ULONG_PTR>(GetProcAddress(advapiModule, "CredWriteW"))
            : 0;
        const ULONG_PTR nativeDelete = advapiModule
            ? reinterpret_cast<ULONG_PTR>(GetProcAddress(advapiModule, "CredDeleteW"))
            : 0;

        for (size_t thunkIndex = 0;; ++thunkIndex)
        {
            IMAGE_THUNK_DATA* thunk = &firstThunk[thunkIndex];
            if (thunk->u1.Function == 0)
                break;

            const IMAGE_THUNK_DATA* nameThunk =
                originalThunk ? &originalThunk[thunkIndex] : nullptr;
            const char* name = ImportName(base, nameThunk);
            const ULONG_PTR current = thunk->u1.Function;
            const bool isRead = SameImportName(name, "CredReadW") ||
                                current == nativeRead;
            const bool isWrite = SameImportName(name, "CredWriteW") ||
                                 current == nativeWrite;
            const bool isDelete = SameImportName(name, "CredDeleteW") ||
                                  current == nativeDelete;
            if (!isRead && !isWrite && !isDelete)
                continue;

            if (isRead)
            {
                if (!m_credReadW)
                    m_credReadW = reinterpret_cast<CredReadWFn>(current);
                if (!PatchSlot(&thunk->u1.Function,
                               reinterpret_cast<ULONG_PTR>(&HookCredReadW),
                               error))
                    return false;
                foundRead = true;
            }
            else if (isWrite)
            {
                if (!m_credWriteW)
                    m_credWriteW = reinterpret_cast<CredWriteWFn>(current);
                if (!PatchSlot(&thunk->u1.Function,
                               reinterpret_cast<ULONG_PTR>(&HookCredWriteW),
                               error))
                    return false;
                foundWrite = true;
            }
            else if (isDelete)
            {
                if (!m_credDeleteW)
                    m_credDeleteW = reinterpret_cast<CredDeleteWFn>(current);
                if (!PatchSlot(&thunk->u1.Function,
                               reinterpret_cast<ULONG_PTR>(&HookCredDeleteW),
                               error))
                    return false;
                foundDelete = true;
            }
        }
    }

    if (!foundRead || !foundWrite)
    {
        error = "EOS SDK does not expose the expected WinCred read/write imports";
        return false;
    }
    if (!foundDelete)
    {
        // Delete is used by the optional Device ID reset path. Reads/writes
        // are sufficient for normal login, so keep the hook usable with SDK
        // builds that omit CredDeleteW.
        m_credDeleteW = nullptr;
    }
    return true;
}

bool EosDeviceIdProfileHook::MakeTarget(LPCWSTR targetName,
                                     std::wstring& result) const
{
    if (!targetName || *targetName == L'\0')
        return false;

    result = NamespacedTarget(targetName);
    return !result.empty() &&
           result.size() <= CRED_MAX_GENERIC_TARGET_NAME_LENGTH;
}

std::wstring EosDeviceIdProfileHook::NamespacedTarget(LPCWSTR targetName) const
{
    if (!targetName)
        return {};

    // Avoid double-prefixing if an SDK helper retries through the same IAT
    // path with the target it received from a previous call.
    if (m_profilePrefix.empty())
        return targetName;
    if (std::wcsncmp(targetName, m_profilePrefix.c_str(),
                     m_profilePrefix.size()) == 0)
    {
        return targetName;
    }
    return m_profilePrefix + targetName;
}

BOOL EosDeviceIdProfileHook::ReadCredential(LPCWSTR targetName, DWORD type,
                                         DWORD flags,
                                         PCREDENTIALW* credential) const
{
    if (!m_credReadW)
    {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    std::wstring namespaced;
    if (!MakeTarget(targetName, namespaced))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return m_credReadW(namespaced.c_str(), type, flags, credential);
}

BOOL EosDeviceIdProfileHook::WriteCredential(PCREDENTIALW credential,
                                          DWORD flags) const
{
    if (!m_credWriteW)
    {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    if (!credential || !credential->TargetName)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    std::wstring namespaced;
    if (!MakeTarget(credential->TargetName, namespaced))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    CREDENTIALW copy = *credential;
    copy.TargetName = const_cast<LPWSTR>(namespaced.c_str());
    return m_credWriteW(&copy, flags);
}

BOOL EosDeviceIdProfileHook::DeleteCredential(LPCWSTR targetName, DWORD type,
                                            DWORD flags) const
{
    if (!m_credDeleteW)
    {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    std::wstring namespaced;
    if (!MakeTarget(targetName, namespaced))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return m_credDeleteW(namespaced.c_str(), type, flags);
}

BOOL WINAPI EosDeviceIdProfileHook::HookCredReadW(LPCWSTR targetName, DWORD type,
                                               DWORD flags,
                                               PCREDENTIALW* credential)
{
    EosDeviceIdProfileHook* active = s_active.load(std::memory_order_acquire);
    return active ? active->ReadCredential(targetName, type, flags, credential)
                  : FALSE;
}

BOOL WINAPI EosDeviceIdProfileHook::HookCredWriteW(PCREDENTIALW credential,
                                                DWORD flags)
{
    EosDeviceIdProfileHook* active = s_active.load(std::memory_order_acquire);
    return active ? active->WriteCredential(credential, flags) : FALSE;
}

BOOL WINAPI EosDeviceIdProfileHook::HookCredDeleteW(LPCWSTR targetName, DWORD type,
                                                 DWORD flags)
{
    EosDeviceIdProfileHook* active = s_active.load(std::memory_order_acquire);
    return active ? active->DeleteCredential(targetName, type, flags) : FALSE;
}


} // namespace semod::eos_lobby
