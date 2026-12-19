@echo off
rem Builds build\MouseBattery.exe with the MSVC toolchain (Visual Studio Build Tools, C++ workload).
setlocal
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (echo Visual Studio Build Tools not found. & exit /b 1)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (echo C++ build tools not installed. & exit /b 1)
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

rem src\ = code, res\ = icon, manifest, version info; build\obj\ = temporary files.
if not exist build\obj mkdir build\obj
rc /nologo /I src /fo build\obj\app.res res\app.rc || exit /b 1
cl /nologo /utf-8 /std:c++20 /O1 /MT /EHsc /W4 /permissive- /DUNICODE /D_UNICODE /DNOMINMAX ^
   /Fobuild\obj\ /Febuild\MouseBattery.exe src\*.cpp build\obj\app.res ^
   /link /SUBSYSTEM:WINDOWS /MANIFEST:NO /OPT:REF /OPT:ICF || exit /b 1
echo Built build\MouseBattery.exe

rem Unit tests for the pure logic (tests\): build and run them; a failing test fails the build.
if not exist build\obj\tests mkdir build\obj\tests
cl /nologo /utf-8 /std:c++20 /EHsc /W4 /permissive- /DUNICODE /D_UNICODE /DNOMINMAX /I src ^
   /Fobuild\obj\tests\ /Febuild\tests.exe tests\tests.cpp src\decode.cpp src\devices.cpp src\text.cpp ^
   src\drain.cpp src\release.cpp || exit /b 1
build\tests.exe || (echo Unit tests failed. & exit /b 1)
