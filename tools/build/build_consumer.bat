@echo off
setlocal
rem One-command proof that the installed SDK is consumable out of tree.
rem Steps: install SDK -> configure stand-alone consumer with find_package ->
rem build -> run. Exits non-zero on any failure with a distinct marker.
call "%~dp0setup_vs_env.bat"
if errorlevel 1 exit /b 1
where cmake.exe >nul 2>nul || (echo CONSUMER_CFG_FAILED CMake 3.24+ is required & exit /b 1)
where ninja.exe >nul 2>nul || (echo CONSUMER_CFG_FAILED Ninja is required & exit /b 1)
cd /d "%~dp0..\.."

set "PREFIX=%CD%\build\sdk"
set "CONSUMER=%CD%\examples\consumer"
set "CBUILD=%CD%\build\consumer"

if not exist "build\ninja-x64\CMakeCache.txt" (
  echo CONSUMER_SDK_MISSING_RUN_BUILD_USER_FIRST
  exit /b 1
)

cmake --install build\ninja-x64 --prefix "%PREFIX%" --config Release
if errorlevel 1 (echo CONSUMER_INSTALL_FAILED & exit /b 1)

cmake -S "%CONSUMER%" -B "%CBUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_PREFIX_PATH="%PREFIX%" -DCMAKE_CXX_COMPILER=cl.exe
if errorlevel 1 (echo CONSUMER_CFG_FAILED & exit /b 1)

cmake --build "%CBUILD%" --config Release
if errorlevel 1 (echo CONSUMER_BUILD_FAILED & exit /b 1)

"%CBUILD%\kb_consumer.exe"
if errorlevel 1 (echo CONSUMER_RUN_FAILED & exit /b 1)
echo CONSUMER_ALL_OK
