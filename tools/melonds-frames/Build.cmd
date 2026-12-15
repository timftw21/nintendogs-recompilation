@echo off
rem Builds the melonDS frame harness (tools/melonds-frames) with Clang/LLVM, CMake and Ninja into data/local/melonds-frames-build (never part of the main build).
rem Usage: tools\melonds-frames\Build.cmd
setlocal
set "HERE=%~dp0"
set "OUT=%HERE%..\..\data\local\melonds-frames-build"

if not defined VCToolsInstallDir call :vs_environment || exit /b 1
where clang-cl >nul 2>nul || if exist "%ProgramFiles%\LLVM\bin\clang-cl.exe" set "PATH=%ProgramFiles%\LLVM\bin;%PATH%"

cmake -S "%HERE%." -B "%OUT%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER_TYPE=LLD || exit /b 1
cmake --build "%OUT%" --target melonds-frames -j 3 || exit /b 1
echo built %OUT%\melonds-frames.exe
exit /b 0

:vs_environment
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo Visual Studio with C++ build tools is required: vswhere.exe was not found.
    exit /b 1
)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio C++ build tools were not found.
    exit /b 1
)
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
exit /b 0
