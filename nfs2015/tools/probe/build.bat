@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build mkdir build
if not defined SDK set SDK=%~dp0..\..\external
cl /nologo /LD /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /Fobuild\ probe.cpp /link /OUT:build\nfs16probe.addon64 user32.lib
