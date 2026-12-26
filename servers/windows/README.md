# Vein for Windows

Shares the screen of the Windows PC that it is installed on: a service (`main.c`, `screen.c`, `input.c`, `sound.c`, `clip.c`) and the window people see (`app/`). Windows 10 or 11, 64 bit.

Open `vein-VERSION-x64.msi` and say yes once. Vein starts with Windows, also on the sign-in screen, and its window opens: a switch for sharing, the address, and PAIR, which shows a code for the iPhone camera and copies the key for other computers. The icon near the clock is red while someone is connected.

- Windows blocks Vein on networks that it calls public. The window says so and opens the right settings page.
- The code never appears in screen recordings or over Vein itself, only on the PC's own screen.
- For many PCs: `msiexec /i vein-VERSION-x64.msi /qn`. The options that `vein-server.exe --help` lists go in the registry, `HKLM\SOFTWARE\Vein`, text value `Options`.
- Uninstalling keeps the key in `C:\ProgramData\Vein`, so that a new install works with the same clients. Delete that folder to make a new key.
- Without a certificate, Windows calls the publisher unknown.

## Build

The programs are built in a Windows VM on a Linux machine with libvirt. To build them, make the VM once with `tools/windows/new-vm.sh` and `core.sh setup`, then run `tools/windows/deploy.sh` and `tools/msi.sh`.
