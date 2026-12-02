@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0external
if not exist build\release mkdir build\release
rc /nologo /fobuild\release\version.res src\version.rc || exit /b 1
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /DHUNTER_SINGLE /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" /Fobuild\release\ src\loader.cpp src\core.cpp build\release\version.res /link /OUT:build\release\hunterdlss.addon64 /OPT:REF "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib || exit /b 1
