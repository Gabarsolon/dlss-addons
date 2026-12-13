@echo off
setlocal
cd /d "%~dp0.."
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not defined SDK set SDK=%~dp0..\external
if not exist build\tests mkdir build\tests
cl /nologo /EHsc /O2 /MD /W3 /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\reshade\include" /I"%SDK%\imgui" /Fobuild\tests\mip_bias.obj tools\test_mip_bias.cpp /Febuild\tests\test_mip_bias.exe /link d3d11.lib d3dcompiler.lib || exit /b 1
build\tests\test_mip_bias.exe %*
