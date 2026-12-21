TeslaTech set-up kit - Windows 10, 64-bit
==========================================

One kit for every PC of the centre: the pods (up to 16) and the console.

Before: Windows 10 (22H2), a local account that signs in, the PC's drivers
(graphics, chipset; Windows Update finds them), and in the BIOS
"Restore on AC power loss" = Power On.

On each PC, signed in as the account that will run TeslaTech:

  Install-Pod.cmd       a pod: asks its number (1-16)
  Install-Console.cmd   the console
  Check-PC.cmd          a report on the PC (changes nothing)
  Uninstall.cmd         back to a normal desktop

The installer copies TeslaTech to C:\TeslaTech and sets the PC to boot
straight into it, with Windows quietened down. Restart afterwards.
A log of each install: C:\TeslaTech\data\logs\install-*.log

To reach Windows later: the console's service menu (Ctrl+Alt+Shift+F12),
"Exit to Windows".

Over SSH from the development PC: battlepod\teslatech\tools\deploy.sh
(see battlepod\docs\INSTALL-CENTRE.md).
