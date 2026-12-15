@echo off
setlocal
call "%~dp0setup_vs_env.bat"
if errorlevel 1 exit /b 1
if not defined WindowsSdkDir (echo DRIVERS_CFG_FAILED Windows SDK and WDK environment variables are missing & exit /b 1)
set "VCTOOLS=%VCToolsInstallDir%"
set "SDKDIR=%WindowsSdkDir%"
set "SDKVER=%WindowsSDKVersion%"
set "INCLUDE=%SDKDIR%Include\%SDKVER%km\crt;%SDKDIR%Include\%SDKVER%km;%SDKDIR%Include\%SDKVER%shared;%VCTOOLS%include"
set "LIB=%SDKDIR%Lib\%SDKVER%km\x64"
set "ROOT=%~dp0..\.."
set "BUILDDIR=%ROOT%\build\drivers"
set "OBJDIR=%BUILDDIR%\obj"
if not exist "%OBJDIR%" mkdir "%OBJDIR%"
if not exist "%BUILDDIR%" mkdir "%BUILDDIR%"

rem One image serves both load paths. Facade is chosen at runtime by the
rem DRIVER_OBJECT Type/Size pair in DriverEntry (see driver/unified/unified.c).
rem The old driver/service and driver/kdmapper sources are kept as history only;
rem shipping two binaries was exactly the confusion this unifies.
set "COMMON=%ROOT%\driver\common\entry.c"
set "UNIFIED=%ROOT%\driver\unified\unified.c"
set "CORE=%ROOT%\build\core\KernBridgeCore.lib"
set "CFLAGS=/nologo /kernel /GS- /c /WX /W4 /Zi /O2 /D_AMD64_ /D_X86_64_ /DKB_KERNEL_MODE /I"%ROOT%\include" /I"%ROOT%\kernel\include" /Fd"%BUILDDIR%\KernBridgeDrivers.pdb" /Fo"%OBJDIR%\\""

cl %CFLAGS% "%COMMON%" "%UNIFIED%"
if errorlevel 1 (echo UNIFIED_COMPILE_FAILED & exit /b 1)

link /nologo /driver /subsystem:native /entry:DriverEntry /nodefaultlib ^
  /out:"%BUILDDIR%\KernBridge.sys" ^
  /pdb:"%BUILDDIR%\KernBridge.pdb" ^
  "%OBJDIR%\entry.obj" "%OBJDIR%\unified.obj" "%CORE%" ^
  /LIBPATH:"%LIB%" ntoskrnl.lib hal.lib
if errorlevel 1 (echo UNIFIED_LINK_FAILED & exit /b 1)

echo DRIVERS_BUILD_OK single image: build\drivers\KernBridge.sys

rem Refresh the bytes compiled into kernbridge_loader.lib. Python is optional:
rem if the generator is unavailable the previous generated source stays intact.
set "PY=python"
if defined KB_LOADER_EXE if exist "%KB_LOADER_EXE%" (
  if not exist "%ROOT%\build\generated" mkdir "%ROOT%\build\generated"
  %PY% "%ROOT%\tools\build\gen_embedded.py" --driver "%ROOT%\build\drivers\KernBridge.sys" --loader "%KB_LOADER_EXE%" --out "%ROOT%\build\generated\embedded_images.cpp"
)
