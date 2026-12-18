@echo off
rem Build both downloads in dist\: the single exe (dist\<version>\BlueScreenSavior.exe) and the full zip
rem with the command-line version. ASCII only: cmd mis-parses UTF-8 batch files.
rem Other versions in dist\ are never touched.
rem Whitelist only: the zip never picks up settings.json, crashes.json, their backups, dumps or reports.
setlocal
cd /d "%~dp0"
for %%f in (BlueScreenSavior.exe diagnose.exe) do (
  if not exist %%f (echo Missing %%f: run build.bat first & exit /b 1)
)
for /f "tokens=3" %%v in ('findstr /c:"#define TOOL_VERSION" src\version.h') do set VER=%%~v
if "%VER%"=="" (echo Cannot read TOOL_VERSION from src\version.h & exit /b 1)
set NAME=BlueScreenSavior-%VER%
set STAGE=%TEMP%\bss-package-%RANDOM%
set OUT=%STAGE%\%NAME%
mkdir "%OUT%\rules" || exit /b 1
copy /y BlueScreenSavior.exe "%OUT%\" >nul || exit /b 1
copy /y diagnose.exe "%OUT%\" >nul || exit /b 1
copy /y rules\*.json "%OUT%\rules\" >nul || exit /b 1
copy /y README.md "%OUT%\" >nul || exit /b 1
copy /y settings.example.json "%OUT%\" >nul || exit /b 1
copy /y third_party\webview2\LICENSE.txt "%OUT%\WebView2-LICENSE.txt" >nul || exit /b 1
copy /y third_party\webview2\NOTICE.txt "%OUT%\WebView2-NOTICE.txt" >nul || exit /b 1
copy /y third_party\cjson\LICENSE "%OUT%\cJSON-LICENSE.txt" >nul || exit /b 1
if not exist dist mkdir dist
if exist "dist\%NAME%.zip" del "dist\%NAME%.zip"
rem Windows tar (bsdtar, built in since Windows 10 1803) writes standard "/" separators;
rem Compress-Archive and .NET ZipFile in Windows PowerShell 5.1 write "\".
"%SystemRoot%\System32\tar.exe" -a -c -f "dist\%NAME%.zip" -C "%STAGE%" "%NAME%" || exit /b 1
rd /s /q "%STAGE%"
if not exist "dist\%VER%" mkdir "dist\%VER%"
copy /y BlueScreenSavior.exe "dist\%VER%\" >nul || exit /b 1
echo Package OK: dist\%VER%\BlueScreenSavior.exe and dist\%NAME%.zip
echo SHA-256:
for %%f in ("dist\%VER%\BlueScreenSavior.exe" "dist\%NAME%.zip") do (
  for /f "skip=1 tokens=1" %%h in ('certutil -hashfile %%f SHA256') do if not "%%h"=="CertUtil:" echo   %%h  %%~nxf
)
