@echo off
setlocal EnableExtensions
cd /d "%~dp0..\dll"

where msbuild >nul 2>nul || (
  echo [ERROR] 请从 "x64 Native Tools Command Prompt for VS 2022" 运行此脚本。
  exit /b 1
)

rem ================================================================
rem SEMOD4 true parallel C++ build
rem   - MSBuild /m:N              : project/task scheduling
rem   - VC++ MultiToolTask        : concurrent CL tasks
rem   - cl.exe /MPN               : multiple source compilation
rem   - /Fo directory mode        : prevents per-source MSBuild batching
rem ================================================================
set "JOBS=%SEMOD4_COMPILE_JOBS%"
if not defined JOBS set "JOBS=%NUMBER_OF_PROCESSORS%"
set /a JOBS=JOBS 2>nul
if errorlevel 1 set "JOBS=8"
if %JOBS% LSS 2 set "JOBS=2"
if %JOBS% GTR 16 set "JOBS=16"

echo [SEMOD4] Parallel C++ workers : %JOBS%
echo [SEMOD4] UseMultiToolTask     : true
echo [SEMOD4] cl.exe option         : /MP%JOBS%
echo [SEMOD4] Object output         : /Fo directory mode
echo [SEMOD4] Binlog                : SEMOD4_parallel_build.binlog

set "CL_MPCount=%JOBS%"
set "MultiProcMaxCount=%JOBS%"
set "UseMultiToolTask=true"
set "EnforceProcessCountAcrossBuilds=true"

set "MP_MARKER=%TEMP%\SEMOD4_parallel_%RANDOM%_%RANDOM%.run"
set "MP_RESULT=%TEMP%\SEMOD4_parallel_%RANDOM%_%RANDOM%.txt"
>"%MP_MARKER%" echo running
start "" /b powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0monitor_parallel_compile.ps1" -MarkerPath "%MP_MARKER%" -ResultPath "%MP_RESULT%" >nul 2>nul

msbuild SEMOD4.sln /m:%JOBS% /nr:false /t:Rebuild /v:minimal /bl:"SEMOD4_parallel_build.binlog" ^
  /p:Configuration=Release /p:Platform=x64 ^
  /p:UseMultiToolTask=true /p:EnforceProcessCountAcrossBuilds=true ^
  /p:MultiProcMaxCount=%JOBS% /p:CL_MPCount=%JOBS%
set "BUILD_RC=%ERRORLEVEL%"
del /q "%MP_MARKER%" >nul 2>nul
timeout /t 1 /nobreak >nul
if exist "%MP_RESULT%" (
  echo [SEMOD4] Measured compiler process peaks:
  type "%MP_RESULT%"
  del /q "%MP_RESULT%" >nul 2>nul
) else (
  echo [SEMOD4] Parallel monitor did not return a result.
)
if not "%BUILD_RC%"=="0" exit /b %BUILD_RC%

if not exist "..\SEMOD4.dll" (
  echo [ERROR] Release 编译结束但项目根目录未找到 SEMOD4.dll。
  exit /b 2
)

for /f "usebackq delims=" %%H in (`powershell -NoProfile -Command "(Get-FileHash -Algorithm SHA256 '..\SEMOD4.dll').Hash.ToLowerInvariant()"`) do set "DLL_SHA256=%%H"
if not defined DLL_SHA256 (
  echo [ERROR] 无法计算 SEMOD4.dll SHA-256。
  exit /b 3
)
>"..\SEMOD4.sha256.txt" echo BUILD_ID=SEMODFREE-20261127-5.23
>>"..\SEMOD4.sha256.txt" echo SHA256=%DLL_SHA256%

echo.
echo [SEMOD4] Build complete.
echo [SEMOD4] 如果想确认并行度，请在编译时打开任务管理器：应同时看到多个 cl.exe/c1xx.exe。
echo [SEMOD4] 也可以用 Visual Studio 打开 dll\SEMOD4_parallel_build.binlog 检查并行 CL 时间线。
