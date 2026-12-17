@echo off
rem EMBERLINE driver (preview): copies the 64-bit and 32-bit drivers to Program Files and registers them as the
rem ASIO device "EMBERLINE". Asks for administrator rights by itself. Close every audio app that uses it first.
net session >nul 2>&1
if errorlevel 1 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
cd /d "%~dp0"
echo.
echo EMBERLINE driver - install
echo ==========================
echo Close VB-Audio Matrix, Voicemeeter and any DAW using EMBERLINE before you go on.
pause
set "D64=%ProgramFiles%\EMBERLINE"
set "D32=%ProgramFiles(x86)%\EMBERLINE"
if not exist "%D64%" mkdir "%D64%"
if not exist "%D32%" mkdir "%D32%"
copy /y "x64\Emberline.dll" "%D64%\Emberline.dll" >nul || goto inuse
copy /y "x86\Emberline.dll" "%D32%\Emberline.dll" >nul || goto inuse
copy /y "README.txt" "%D64%\README.txt" >nul
copy /y "Uninstall EMBERLINE.cmd" "%D64%\Uninstall EMBERLINE.cmd" >nul
"%SystemRoot%\System32\regsvr32.exe" /s "%D64%\Emberline.dll" || goto regfail
"%SystemRoot%\SysWOW64\regsvr32.exe" /s "%D32%\Emberline.dll" || goto regfail
echo.
echo Done. Pick "EMBERLINE" as an ASIO device in your audio app (VB-Audio Matrix, Voicemeeter, a DAW).
echo Its control panel button opens the EMBERLINE settings. Uninstall: "%D64%\Uninstall EMBERLINE.cmd"
pause
exit /b 0
:inuse
echo.
echo Could not replace the driver: an audio app still has EMBERLINE open. Close it and run this again.
pause
exit /b 1
:regfail
echo.
echo Registering the driver failed. Run this again; if it keeps failing, see README.txt.
pause
exit /b 1
