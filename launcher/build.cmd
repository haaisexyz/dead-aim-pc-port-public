@echo off
rem Builds the launcher: "Resident Evil Dead Aim.exe" in the project folder (needs only Windows).
cd /d "%~dp0.."
if not exist launcher\app.ico powershell -NoProfile -ExecutionPolicy Bypass -File launcher\make_icon.ps1
"%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /target:winexe /optimize /codepage:65001 /win32icon:launcher\app.ico /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /r:System.Web.Extensions.dll /out:"Resident Evil Dead Aim.exe" launcher\Launcher.cs
if errorlevel 1 (echo Build failed.& exit /b 1)
echo Built "Resident Evil Dead Aim.exe"
