@echo off
rem EMBERLINE driver: unregisters and removes both drivers. Your settings (HKCU\Software\EMBER16\EMBERLINE) stay.
net session >nul 2>&1
if errorlevel 1 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
echo Close every audio app that uses EMBERLINE, then press a key.
pause >nul
set "D64=%ProgramFiles%\EMBERLINE"
set "D32=%ProgramFiles(x86)%\EMBERLINE"
if exist "%D64%\Emberline.dll" "%SystemRoot%\System32\regsvr32.exe" /s /u "%D64%\Emberline.dll"
if exist "%D32%\Emberline.dll" "%SystemRoot%\SysWOW64\regsvr32.exe" /s /u "%D32%\Emberline.dll"
del /q "%D32%\Emberline.dll" 2>nul & rmdir "%D32%" 2>nul
del /q "%D64%\Emberline.dll" "%D64%\README.txt" 2>nul
echo EMBERLINE is removed. (This folder empties once the window closes.)
pause
(goto) 2>nul & del /q "%~f0" & rmdir "%D64%" 2>nul
