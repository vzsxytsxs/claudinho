@echo off
rem Builds bin\claudinho.exe (x64, no dependencies) and runs its self-test. Needs the Visual Studio Build Tools (C++).
setlocal
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set VS=%%i
if not defined VS (echo Visual Studio Build Tools not found & exit /b 1)
set PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
if not exist bin mkdir bin
rc /nologo /fo bin\app.res app.rc || exit /b 1
cl /nologo /utf-8 /O2 /MT /EHsc /W4 /std:c++20 /permissive- main.cpp bin\app.res /Febin\claudinho.exe /Fobin\ /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:app.manifest user32.lib gdi32.lib shell32.lib comdlg32.lib gdiplus.lib advapi32.lib || exit /b 1
start /wait "" bin\claudinho.exe --selftest
if errorlevel 1 (echo SELF-TEST FAILED at line %errorlevel% & exit /b 1)
echo Self-test OK
