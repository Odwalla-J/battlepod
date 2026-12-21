@echo off
rem TeslaTech: make this PC the centre's console. Double-click; it asks for
rem administrator rights, then installs (TeslaTech\teslatech\install\install.ps1).
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0'" & exit /b)
cd /d "%~dp0"
echo.
echo  TeslaTech - install the CONSOLE
echo.
set /p PW=This Windows account's password (Enter if it has none): 
set /p ADDR=Give the centre's network adapter the fixed address 10.10.0.10? (y/n): 
set EXTRA=
if /i "%ADDR%"=="y" (
  powershell -NoProfile -Command "Get-NetAdapter -Physical | Format-Table Name, Status, LinkSpeed, InterfaceDescription"
  set /p NIC=Name of the adapter wired to the pods' switch: 
)
if /i "%ADDR%"=="y" set EXTRA=-Address auto -Adapter "%NIC%"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0TeslaTech\teslatech\install\install.ps1" -Role console -Password "%PW%" %EXTRA% -Apply
echo.
echo  Restart the PC: it comes up as the console.
pause
