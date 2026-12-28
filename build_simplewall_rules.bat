@echo off
setlocal EnableExtensions

cd /d "%~dp0..\builder" || goto failed
call build_simplewall_rules update %~dp0bin\profile_internal.xml %~dp0bin\profile_internal.xml
if errorlevel 1 goto failed

rem strip LZNT1 terminator appended by builder (RtlDecompressBuffer rejects it, profile hash check fails at startup)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0strip_lznt1_terminator.ps1"
if errorlevel 1 goto failed

goto end

:failed
echo build failed!

:end
pause
