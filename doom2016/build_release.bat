@echo off
rem Release: one add-on for OpenGL and Vulkan (loader and core linked together), without captures or test controls.
rem opengl32 is delay-loaded: in the Vulkan game the file next to the exe is a second ReShade.
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0external
if not exist build\release mkdir build\release
rc /nologo /fo build\release\version.res src\version.rc || exit /b 1
cl /nologo /MP /LD /EHsc /O2 /MD /W3 /std:c++20 /DD16_STANDALONE /DD16_RELEASE /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" /I"%SDK%\vulkan" /Fobuild\release\ src\loader.cpp src\vk_layer.cpp src\core.cpp src\vk_core.cpp /link build\release\version.res /OUT:build\release\doomdlss.addon64 /IMPLIB:build\release\doomdlss.lib "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib opengl32.lib d3d11.lib dxgi.lib delayimp.lib /DELAYLOAD:opengl32.dll || exit /b 1
