@echo off
rem TeslaTech: a report on this PC (Windows, graphics, screens, serial boards,
rem network, set-up). Changes nothing.
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0'" & exit /b)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0TeslaTech\teslatech\install\check-pc.ps1"
pause
