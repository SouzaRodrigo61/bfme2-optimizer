@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat"
if errorlevel 1 exit /b 1

if not exist build\test mkdir build\test

echo [1/4] Regenerating ______edain_4k_perf.big...
python scripts\build_perf_big.py
if errorlevel 1 exit /b 1

echo [2/4] Building project binaries...
call build.bat
if errorlevel 1 exit /b 1

echo [3/4] Compiling and running C++ hook offline test harness...
cl /nologo /O2 /MT /std:c++17 /EHsc ^
  tests\test_hook.cpp ^
  /Fe:build\test\test_hook.exe ^
  /Fo:build\test\ ^
  /link ws2_32.lib
if errorlevel 1 exit /b 1

copy /y dist\dinput8.dll build\test\dinput8.dll >nul
build\test\test_hook.exe
if errorlevel 1 exit /b 1

echo [4/4] Running Python BIG4 and CLI invariant suite...
python tests\test_suite.py
if errorlevel 1 exit /b 1

echo.
echo === ALL OFFLINE TESTS PASSED ===
