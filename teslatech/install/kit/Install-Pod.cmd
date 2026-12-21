@echo off
rem TeslaTech: make this PC a pod. Double-click; it asks for administrator rights
rem and the pod's number, then installs (TeslaTech\teslatech\install\install.ps1).
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0'" & exit /b)
cd /d "%~dp0"
echo.
echo  TeslaTech - install a POD
echo.
set /p POD=Which pod is this (1 to 16)? 
set /p PW=This Windows account's password (Enter if it has none): 
set /a OCTET=10+POD
set /p ADDR=Give it the centre's fixed address 10.10.0.%OCTET%? (y/n): 
set EXTRA=
if /i "%ADDR%"=="y" set EXTRA=-Address auto
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0TeslaTech\teslatech\install\install.ps1" -Role pod -Pod %POD% -Password "%PW%" %EXTRA% -Apply
echo.
echo  Restart the PC: it comes up as pod %POD%.
pause
