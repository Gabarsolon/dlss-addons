@echo off
rem Release: one add-on (loader and core linked together), without captures or test controls.
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0external
if not exist build\release mkdir build\release
rc /nologo /fo build\release\version.res src\version.rc || exit /b 1
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /DWNO_STANDALONE /DWNO_RELEASE /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" /Fobuild\release\ src\loader.cpp src\core.cpp build\release\version.res /link /OUT:build\release\wnodlss.addon64 /IMPLIB:build\release\wnodlss.lib "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib opengl32.lib d3d11.lib dxgi.lib || exit /b 1
