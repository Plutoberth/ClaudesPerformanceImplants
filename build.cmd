@echo off
rem Builds build\ClaudesPerformanceImplants.dll with the Visual Studio 2022 x64 tools (C++ workload).
rem Needs the header-only RED4ext.SDK 1.1.0: git clone --branch 1.1.0 https://github.com/wopss/RED4ext.SDK deps\RED4ext.SDK
rem or set RED4EXT_SDK to an existing checkout.
setlocal
cd /d "%~dp0"
if "%RED4EXT_SDK%"=="" set RED4EXT_SDK=%~dp0deps\RED4ext.SDK
if not exist "%RED4EXT_SDK%\include\RED4ext\Api\v1\Sdk.hpp" (echo RED4ext.SDK not found at %RED4EXT_SDK% & exit /b 1)
if "%VSCMD_ARG_TGT_ARCH%"=="x64" goto build
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
if not exist "%VSWHERE%" (echo Visual Studio not found & exit /b 1)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VSDIR=%%i
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (echo Visual Studio C++ tools not found & exit /b 1)
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul || exit /b 1
:build
if not exist build mkdir build
cl /nologo /Brepro /O2 /MD /EHsc /std:c++20 /W4 /wd4100 /wd4505 /DUNICODE /D_UNICODE /I"%RED4EXT_SDK%\include" ^
   /Fo"build\\" src\Main.cpp /LD /link /Brepro /OUT:build\ClaudesPerformanceImplants.dll /PDB:build\ClaudesPerformanceImplants.pdb /IMPLIB:build\ClaudesPerformanceImplants.lib /DEBUG /OPT:REF /OPT:ICF || exit /b 1
echo Built build\ClaudesPerformanceImplants.dll
