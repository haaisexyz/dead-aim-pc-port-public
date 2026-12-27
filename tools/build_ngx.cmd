@echo off
setlocal
cd /d "%~dp0.."
if not exist .build\nvidia_dlss\include\nvsdk_ngx.h exit /b 2
if not defined VCToolsInstallDir call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
cl /nologo /std:c++17 /MT /LD /O2 /EHsc /I.build\nvidia_dlss\include /Fo.build\rda_dlss.obj recomp\ngx\dlss.cpp /link /IMPLIB:.build\rda_dlss.lib /OUT:.build\rda_dlss.dll .build\nvidia_dlss\lib\Windows_x86_64\x64\nvsdk_ngx_s.lib d3d12.lib d3dcompiler.lib dxgi.lib shell32.lib advapi32.lib ole32.lib user32.lib
if errorlevel 1 exit /b 1
if not exist bin\ngx mkdir bin\ngx
copy /y .build\rda_dlss.dll bin\ngx\ || exit /b 1
copy /y .build\nvidia_dlss\lib\Windows_x86_64\rel\nvngx_dlss.dll bin\ngx\ || exit /b 1
copy /y .build\nvidia_dlss\LICENSE.txt bin\ngx\ || exit /b 1
