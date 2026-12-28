@echo off
setlocal EnableExtensions

cd /d "%~dp0..\builder" || goto failed
call build simplewall 3.9.3 simplewall
if errorlevel 1 goto failed

goto end

:failed
echo build failed!

:end
pause
