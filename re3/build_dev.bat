@echo off
rem build_dev.bat        loader and core
rem build_dev.bat core   core only; safe while the game runs
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0external
if not exist build\dev mkdir build\dev
if /i "%~1"=="core" goto core
cl /nologo /LD /EHsc /O2 /MT /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /DRE3_DEV /I"%SDK%\reshade\include" /I"%SDK%\imgui" /Fobuild\dev\loader.obj src\loader.cpp /link /OUT:build\dev\re3dlaa.addon64 user32.lib || exit /b 1
:core
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /DRE3_DEV /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" /Fobuild\dev\core.obj src\core.cpp /link /OUT:build\dev\re3dlaa_core.dll "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib d3d12.lib || exit /b 1
