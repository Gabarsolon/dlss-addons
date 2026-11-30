@echo off
rem Development only: stable loader plus reloadable rendering core.
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0external
if not exist build\dev mkdir build\dev
if /i "%~1"=="core" goto core
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /Fobuild\dev\dev_loader.obj src\dev_loader.cpp /link /OUT:build\dev\wddlss.addon64 user32.lib || exit /b 1
:core
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /DWDDLSS_DEV /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" /Fobuild\dev\wddlss.obj src\wddlss.cpp /link /OUT:build\dev\wddlss_core.dll "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib
