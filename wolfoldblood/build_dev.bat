@echo off
rem build_dev.bat        loader + core (game must be closed to install the loader)
rem build_dev.bat core   core only (safe to install while the game runs)
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0external
rem Optional: NVIDIA RTX Video SDK 1.1 (kept outside the repository) for the videos.
set VIDEO=
if defined RTX_VIDEO_SDK set VIDEO=/DWOB_VIDEO_SDK /I"%RTX_VIDEO_SDK%\include"
if not exist build\dev mkdir build\dev
if /i "%~1"=="core" goto core
cl /nologo /LD /EHsc /O2 /MT /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /Fobuild\dev\loader.obj src\loader.cpp /link /OUT:build\dev\wobdlss.addon64 /IMPLIB:build\dev\loader.lib user32.lib || exit /b 1
:core
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" %VIDEO% /Fobuild\dev\core.obj src\core.cpp /link /OUT:build\dev\wobdlss_core.dll /IMPLIB:build\dev\core.lib "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib opengl32.lib d3d11.lib dxgi.lib || exit /b 1
