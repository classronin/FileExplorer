@echo off
setlocal EnableExtensions
pushd "%~dp0"

set "OUT=%~dp0FileExplorer-src.zip"
if exist "%OUT%" del /q "%OUT%"

set "TAR=%SystemRoot%\System32\tar.exe"
if not exist "%TAR%" set "TAR=tar"

set "STAGE=%TEMP%\FileExplorer-src-%RANDOM%%RANDOM%"
if exist "%STAGE%" rd /s /q "%STAGE%"
mkdir "%STAGE%" || goto :fail

xcopy /q /y build.bat "%STAGE%\" >nul || goto :fail
xcopy /q /y package.bat "%STAGE%\" >nul || goto :fail
xcopy /q /y README.md "%STAGE%\" >nul || goto :fail
xcopy /q /y FileExplorer.rc "%STAGE%\" >nul || goto :fail
xcopy /q /y FileExplorer.ico "%STAGE%\" >nul || goto :fail
xcopy /q /y /i /s src "%STAGE%\src" >nul || goto :fail

pushd "%STAGE%"
"%TAR%" -a -c -f "%OUT%" --options zip:compression=store ^
  build.bat package.bat README.md FileExplorer.rc FileExplorer.ico src
if errorlevel 1 goto :fail_stage
popd

rd /s /q "%STAGE%"
echo Package OK: %OUT%
popd
exit /b 0

:fail_stage
popd
:fail
if exist "%STAGE%" rd /s /q "%STAGE%"
echo Package failed.
popd
exit /b 1
