@echo off
@setlocal enableextensions
cd /d "%~dp0"

rem VS 2022 (matches the v143 toolset used by CI)
set "VSALL="

for %%E in (Community Professional Enterprise BuildTools) do (
	if exist "%ProgramFiles%\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvarsall.bat" (
		set "VSALL=%ProgramFiles%\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvarsall.bat"
		goto vsfound
	)
)

for %%E in (Community Professional Enterprise BuildTools) do (
	if exist "%ProgramFiles%\Microsoft Visual Studio\18\%%E\VC\Auxiliary\Build\vcvarsall.bat" (
		set "VSALL=%ProgramFiles%\Microsoft Visual Studio\18\%%E\VC\Auxiliary\Build\vcvarsall.bat"
		goto vsfound
	)
)

echo Visual Studio was not found...

goto end

:vsfound
call "%VSALL%" amd64_arm64

:start
msbuild simplewall.sln -property:Configuration=Release -property:Platform=x64 -verbosity:normal
if errorlevel 1 goto failed

msbuild simplewall.sln -property:Configuration=Release -property:Platform=ARM64 -verbosity:normal
if errorlevel 1 goto failed

echo done...

goto end

:failed
echo build failed...

:end
pause
