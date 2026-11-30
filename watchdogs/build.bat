@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build mkdir build
rc /nologo /fo build\version.res src\version.rc || exit /b 1
rem SDK must contain reshade\include, ngx (headers and ngx\libs) and imgui.
if not defined SDK set SDK=%~dp0external
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /Zi /Fdbuild\ /I"%SDK%\reshade\include" /I"%SDK%\ngx" /I"%SDK%\imgui" /Fobuild\ src\wddlss.cpp /link /OUT:build\wddlss.addon64 /DEBUG /OPT:REF /PDB:build\wddlss.pdb build\version.res "%SDK%\ngx\libs\nvsdk_ngx_d.lib" user32.lib advapi32.lib d3dcompiler.lib
