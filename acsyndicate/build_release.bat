@echo off
rem Release build: one acsdlss.addon64 with the core inside and no test code.
rem SDK must hold reshade\include, imgui and ngx (headers, ngx\libs\nvsdk_ngx_d.lib).
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build\release mkdir build\release
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /DACS_SINGLE /I"%SDK%\reshade\include" /I"%SDK%\imgui" /I"%SDK%\ngx" /Fobuild\release\ src\loader.cpp src\core.cpp /link /OUT:build\release\acsdlss.addon64 "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib
