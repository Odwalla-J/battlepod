@echo off
rem TeslaTech: back to a normal Windows desktop (C:\TeslaTech stays on the disk).
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0'" & exit /b)
powershell -NoProfile -ExecutionPolicy Bypass -File "C:\TeslaTech\teslatech\install\install.ps1" -Undo -Apply
echo.
echo  Restart the PC for the desktop.
pause
