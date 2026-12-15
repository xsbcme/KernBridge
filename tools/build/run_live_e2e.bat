@echo off
setlocal
set "ROOT=%~dp0..\.."
set "BIN=%ROOT%\build\ninja-x64"
set "SYS=%ROOT%\build\drivers\KernBridge.sys"
set "JSONDIR=%ROOT%\build\reports"
if not exist "%JSONDIR%" mkdir "%JSONDIR%"

echo ==
echo == Live E2E must run in an ELEVATED shell. kblive/kbstress refuse
echo == to start without an elevated token (driver load + cross-process access).
echo ==

echo == 1. Service facade + IOCTL transport (18 base cases + 6 negative cases)
"%BIN%\kblive.exe" --loader service --driver "%SYS%" --service KernBridgeE2E ^
  --transport ioctl --json "%JSONDIR%\live-service-ioctl.json"
echo SERVICE_E2E_EXIT=%errorlevel%

echo == 2. kdmapper facade + Section transport (embedded: km.exe exits after
echo ==    DriverEntry returns; the channel uses a system-space view and stays up)
"%BIN%\kblive.exe" --embedded --loader kdmapper --transport section ^
  --json "%JSONDIR%\live-kdmapper-section.json"
echo KDMAPPER_E2E_EXIT=%errorlevel%

echo == 3. Lifecycle stress: 20 load/ping/stop/unload cycles
"%BIN%\kbstress.exe" --mode cycle --iterations 20 --embedded
echo CYCLE_EXIT=%errorlevel%

echo == 4. Concurrent Stop: 8 clients, exactly one must win
"%BIN%\kbstress.exe" --mode concurrent-stop --clients 8 --embedded
echo CONCURRENT_STOP_EXIT=%errorlevel%

echo == 5. DriverUnload vs Stop race (service facade, no crash = pass)
"%BIN%\kbstress.exe" --mode unload-vs-stop --embedded
echo UNLOAD_VS_STOP_EXIT=%errorlevel%

echo == 6. Rapid reload: 30 load/unload with no ping (init cleanup path)
"%BIN%\kbstress.exe" --mode rapid-reload --iterations 30 --embedded
echo RAPID_RELOAD_EXIT=%errorlevel%

echo ==
echo == Expected: every *_EXIT=0 and each SUMMARY has fail=0.
echo == Negative cases (neg_*) must report PASS = the kernel rejected them.
echo ==
