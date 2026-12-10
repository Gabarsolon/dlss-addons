@echo off
rem Single DLL test build. Install only while the game is closed.
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0external
set TEW_OUT=build\standalone
set TEW_DIAGNOSTICS=
if /i "%~1"=="memory" set TEW_OUT=build\memory-diagnostic
if /i "%~1"=="memory" set TEW_DIAGNOSTICS=/DTEW_MEMORY_DIAGNOSTICS
if /i "%~1"=="memory-native" set TEW_OUT=build\memory-native
if /i "%~1"=="memory-native" set TEW_DIAGNOSTICS=/DTEW_MEMORY_DIAGNOSTICS /DTEW_NATIVE_MEMORY_DIAGNOSTICS
if not exist %TEW_OUT% mkdir %TEW_OUT%
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /DTEW_STANDALONE %TEW_DIAGNOSTICS% /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" /Fo%TEW_OUT%\ src\loader.cpp src\core.cpp /link /OUT:%TEW_OUT%\tewdlss.addon64 /IMPLIB:%TEW_OUT%\tewdlss.lib "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib || exit /b 1
