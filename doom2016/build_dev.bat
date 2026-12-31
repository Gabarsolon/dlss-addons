@echo off
rem build_dev.bat        loader + core (game must be closed to install the loader)
rem build_dev.bat core   core only (safe to install while the game runs)
rem opengl32 is delay-loaded: in the Vulkan game the file next to the exe is a second ReShade.
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0external
if not exist build\dev mkdir build\dev
if /i "%~1"=="core" goto core
cl /nologo /LD /EHsc /O2 /MT /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\vulkan" /Fobuild\dev\ src\loader.cpp src\vk_layer.cpp /link /OUT:build\dev\doomdlss.addon64 /IMPLIB:build\dev\loader.lib user32.lib || exit /b 1
:core
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" /I"%SDK%\vulkan" /Fobuild\dev\ src\core.cpp src\vk_core.cpp /link /OUT:build\dev\doomdlss_core.dll /IMPLIB:build\dev\core.lib "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib opengl32.lib d3d11.lib dxgi.lib delayimp.lib /DELAYLOAD:opengl32.dll || exit /b 1
