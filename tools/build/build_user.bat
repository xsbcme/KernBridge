@echo off
setlocal
call "%~dp0setup_vs_env.bat"
if errorlevel 1 exit /b 1
where cmake.exe >nul 2>nul || (echo USER_CFG_FAILED CMake 3.24+ is required & exit /b 1)
where ninja.exe >nul 2>nul || (echo USER_CFG_FAILED Ninja is required & exit /b 1)
cd /d "%~dp0..\.."

if not defined KB_REQUIRE_EMBEDDED_IMAGES set "KB_REQUIRE_EMBEDDED_IMAGES=OFF"

cmake -S . -B build\ninja-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DBUILD_TESTING=ON -DKB_BUILD_TESTS=ON -DKB_BUILD_TOOLS=ON ^
  -DKB_REQUIRE_EMBEDDED_IMAGES=%KB_REQUIRE_EMBEDDED_IMAGES% ^
  -DCMAKE_CXX_COMPILER=cl.exe
if errorlevel 1 (echo USER_CFG_FAILED & exit /b 1)

cmake --build build\ninja-x64
if errorlevel 1 (echo USER_BUILD_FAILED & exit /b 1)

ctest --test-dir build\ninja-x64 --output-on-failure
if errorlevel 1 (echo USER_TEST_FAILED & exit /b 1)
echo USER_ALL_OK
