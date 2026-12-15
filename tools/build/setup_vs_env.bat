@echo off
rem Discover Visual Studio with the x64 MSVC toolchain; no machine-specific paths.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo VS_ENV_FAILED vswhere.exe was not found; install Visual Studio 2022 C++ Build Tools
  exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL (
  echo VS_ENV_FAILED no Visual Studio installation with x64 MSVC tools was found
  exit /b 1
)
call "%VSINSTALL%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
if errorlevel 1 exit /b 1
where cl.exe >nul 2>nul || (echo VS_ENV_FAILED cl.exe is unavailable & exit /b 1)
exit /b 0
