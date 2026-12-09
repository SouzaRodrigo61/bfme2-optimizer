@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat"
if errorlevel 1 exit /b 1

if not exist build mkdir build
if not exist dist mkdir dist

echo [1/3] Building 32-bit dinput8.dll hook...
cl /nologo /O2 /MT /std:c++17 /EHsc /LD ^
  src\hook\dinput8_proxy.cpp ^
  /Fe:dist\dinput8.dll ^
  /Fo:build\ ^
  /link /DEF:src\hook\dinput8.def winmm.lib ws2_32.lib
if errorlevel 1 exit /b 1

echo [2/3] Compiling embedded DLL + Visual + 4K Patch resources...
rc /nologo /fo build\installer.res src\installer\resource.rc
if errorlevel 1 exit /b 1

echo [3/3] Building standalone bfme-optimizer.exe (GUI + CLI)...
cl /nologo /O2 /MT /std:c++17 /EHsc ^
  src\installer\main.cpp build\installer.res ^
  /Fe:dist\bfme-optimizer.exe ^
  /Fo:build\ ^
  /link advapi32.lib shell32.lib user32.lib gdi32.lib comctl32.lib dwmapi.lib
if errorlevel 1 exit /b 1

echo Build succeeded! Standalone installer: dist\bfme-optimizer.exe
dir /b dist\
