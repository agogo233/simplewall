@echo off
setlocal EnableExtensions

py -3 --version >nul 2>nul
if not errorlevel 1 (
	py -3 "%~dp0build_locale.py" --name-short=simplewall
) else (
	python "%~dp0build_locale.py" --name-short=simplewall
)

if errorlevel 1 (
	echo locale build failed!
	pause
	exit /b %errorlevel%
)

pause
