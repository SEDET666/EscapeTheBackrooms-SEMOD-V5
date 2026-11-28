#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincred.h>

namespace semod::eos_lobby {

// Isolates the Windows Credential Manager namespace used by the EOS SDK.
//
// EOS Device ID itself is still created and authenticated by EOS.  The hook
// only changes the credential target passed by the selected SDK module, which
// lets independent SEMOD EOS runtime instances use separate persistent Device IDs under
// the same Windows account.
class EosDeviceIdProfileHook final
{
public:
    EosDeviceIdProfileHook() = default;
    ~EosDeviceIdProfileHook();

    EosDeviceIdProfileHook(const EosDeviceIdProfileHook&) = delete;
    EosDeviceIdProfileHook& operator=(const EosDeviceIdProfileHook&) = delete;

    // Installs an IAT hook on the supplied EOS SDK module.  An empty profile
    // intentionally means "legacy/default credentials" and does nothing.
    bool Install(HMODULE module, const std::string& profile,
                 std::string& error);
    void Uninstall();

    bool IsInstalled() const noexcept { return m_installed; }
    const std::string& Profile() const noexcept { return m_profile; }

    // Profile names become part of a WinCred target name. Keep them strict so
    // a command line cannot introduce separators or control characters.
    static bool IsValidProfile(const std::string& profile,
                               std::string* error = nullptr);

private:
    using CredReadWFn = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, PCREDENTIALW*);
    using CredWriteWFn = BOOL(WINAPI*)(PCREDENTIALW, DWORD);
    using CredDeleteWFn = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD);

    struct ImportPatch
    {
        ULONG_PTR* Slot = nullptr;
        ULONG_PTR Original = 0;
    };

    static std::atomic<EosDeviceIdProfileHook*> s_active;

    static BOOL WINAPI HookCredReadW(LPCWSTR targetName, DWORD type,
                                     DWORD flags, PCREDENTIALW* credential);
    static BOOL WINAPI HookCredWriteW(PCREDENTIALW credential, DWORD flags);
    static BOOL WINAPI HookCredDeleteW(LPCWSTR targetName, DWORD type,
                                       DWORD flags);

    bool PatchModuleImports(HMODULE module, std::string& error);
    bool PatchSlot(ULONG_PTR* slot, ULONG_PTR replacement,
                   std::string& error);
    void RestorePatches();

    std::wstring NamespacedTarget(LPCWSTR targetName) const;
    bool MakeTarget(LPCWSTR targetName, std::wstring& result) const;

    BOOL ReadCredential(LPCWSTR targetName, DWORD type, DWORD flags,
                       PCREDENTIALW* credential) const;
    BOOL WriteCredential(PCREDENTIALW credential, DWORD flags) const;
    BOOL DeleteCredential(LPCWSTR targetName, DWORD type, DWORD flags) const;

    HMODULE m_module = nullptr;
    std::string m_profile;
    std::wstring m_profilePrefix;
    std::vector<ImportPatch> m_patches;
    HANDLE m_profileMutex = nullptr;
    CredReadWFn m_credReadW = nullptr;
    CredWriteWFn m_credWriteW = nullptr;
    CredDeleteWFn m_credDeleteW = nullptr;
    bool m_installed = false;
};


} // namespace semod::eos_lobby
