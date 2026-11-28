@echo off
cd /d "%~dp0..\src-tauri"
cargo tauri dev
pause
