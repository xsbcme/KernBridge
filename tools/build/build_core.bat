@echo off
setlocal
call "%~dp0setup_vs_env.bat"
if errorlevel 1 exit /b 1
if not defined WindowsSdkDir (echo CORE_CFG_FAILED Windows SDK and WDK environment variables are missing & exit /b 1)
set "VCTOOLS=%VCToolsInstallDir%"
set "SDKDIR=%WindowsSdkDir%"
set "SDKVER=%WindowsSDKVersion%"
rem /kernel mode: never include ucrt/um; kernel CRT lives in km\crt
set "INCLUDE=%SDKDIR%Include\%SDKVER%km\crt;%SDKDIR%Include\%SDKVER%km;%SDKDIR%Include\%SDKVER%shared;%VCTOOLS%include"
set "LIB=%VCTOOLS%lib\x64;%SDKDIR%Lib\%SDKVER%km\x64"
set "ROOT=%~dp0..\.."
set "BUILDDIR=%ROOT%\build\core"
set "OBJDIR=%BUILDDIR%\obj"
if not exist "%OBJDIR%" mkdir "%OBJDIR%"
if not exist "%BUILDDIR%" mkdir "%BUILDDIR%"

cl /nologo /kernel /GS- /c /WX /W4 /Zi /O2 /D_AMD64_ /D_X86_64_ /DKB_KERNEL_MODE ^
  /I"%ROOT%\include" /I"%ROOT%\kernel\include" ^
  /Fd"%BUILDDIR%\KernBridgeCore.pdb" ^
  /Fo"%OBJDIR%\\" ^
  "%ROOT%\kernel\src\dispatch.c" ^
  "%ROOT%\kernel\src\primitives.c" ^
  "%ROOT%\kernel\src\process.c" ^
  "%ROOT%\kernel\src\unrestricted.c" ^
  "%ROOT%\kernel\src\channel.c"
if errorlevel 1 (echo CORE_COMPILE_FAILED & exit /b 1)

lib /nologo /OUT:"%BUILDDIR%\KernBridgeCore.lib" "%OBJDIR%\*.obj"
if errorlevel 1 (echo CORE_LIB_FAILED & exit /b 1)
echo CORE_BUILD_OK
