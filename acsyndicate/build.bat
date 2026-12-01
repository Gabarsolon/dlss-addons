@echo off
rem Development build: loader plus a hot swappable core with the capture and test code.
rem The release is build_release.bat. SDK must hold reshade\include, imgui and ngx.
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build mkdir build
rem Optional RTX Video SDK, kept outside the repository. Development prototype only.
set VIDEO_FLAGS=
if defined RTX_VIDEO_SDK set VIDEO_FLAGS=/DACS_VIDEO_SDK /I"%RTX_VIDEO_SDK%\include"
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /Fobuild\ src\loader.cpp /link /OUT:build\acsdlss.addon64 user32.lib || exit /b 1
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /DACS_DEV /I"%SDK%\ngx" %VIDEO_FLAGS% /I"%SDK%\reshade\include" /Fobuild\ src\core.cpp /link /OUT:build\acsdlss_core.dll "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib
