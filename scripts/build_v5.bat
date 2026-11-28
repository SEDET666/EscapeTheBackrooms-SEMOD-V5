@echo off
setlocal
cd /d "%~dp0.."
echo [0/2] Checking SEMOD Free source files...
py -3 "scripts\check_project.py"
if errorlevel 1 exit /b %errorlevel%
for %%F in (
  "dll\ThirdParty\MinHook\libMinHook.x64.lib"
  "dll\ThirdParty\Steam\steam_api64.lib"
  "dll\ThirdParty\Opus\lib\libopus.lib"
  "dll\ThirdParty\EOS\SEMOD_EOSSDK-Win64-Shipping.dll"
  "src-tauri\resources\coding-sdk\rg.exe"
) do if not exist "%%~F" (
  echo [ERROR] Missing build dependency: %%~F
  exit /b 1
)
if not exist "SEMOD_Free_Data\Settings" mkdir "SEMOD_Free_Data\Settings"
echo [1/2] Building SEMOD Free native runtime (Release x64)...
call "scripts\build_dll.bat"
if errorlevel 1 exit /b %errorlevel%
echo [2/2] Building SEMOD Free desktop client...
cargo build --release --features custom-protocol --manifest-path "src-tauri\Cargo.toml"
if errorlevel 1 exit /b %errorlevel%
echo SEMOD Free build complete.
