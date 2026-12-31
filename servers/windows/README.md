# Vein for Windows

Vein Remote runs on 64-bit Windows 10 and 11. The sharing service requires AVX2. Keep Vein on a trusted network.

## Choose a download

Use the [0.2.0 release files](https://github.com/blooddownunder/vein/releases). Check the publisher and compare `Get-FileHash .\vein-0.2.0-x64.msi -Algorithm SHA256` with `SHA256SUMS.txt`. Local development packages are unsigned.

- **Connect only:** extract `vein-0.2.0-windows-viewer-x64.zip` and open `VeinViewer.exe`. The [viewer](../../clients/web) opens in your browser. No administrator or service is needed.
- **Share this PC:** open `vein-0.2.0-x64.msi` and approve installation. The service starts with Windows and can show the sign-in screen and administrative prompts. The Start menu has **Vein** for sharing and **Vein Remote** for connecting.

## Pair a device

1. Open **Vein** and turn sharing on. Check that the Windows network profile is Private and that you trust the network.
2. Choose **PAIR**, approve the administrator prompt and check **Address**. If you have multiple adapters, choose the address on the same network as the other device. Name the phone or laptop, choose **Control** or **View only**, then **Create**. Disconnect existing viewers before showing a new invitation.
3. Scan with the iPhone camera or choose **COPY LINK** and paste the private invitation into the laptop viewer. Check the address and connect within five minutes. Use a separate invitation for each device.
4. Return to **PAIR** to see access, revoke a device or enable **Discoverable on this LAN**. The original shared key appears separately. Revoke it only after migrating every older client.

The invitation uses the active service's port and listening address. If you have several network adapters, check that the address is reachable from your other device. Vein asks Windows to exclude the pairing window from screen capture and the copied link from clipboard history and sync. Send the link privately.

- Windows blocks Vein on networks that it calls public. The window says so and opens the right settings page.
- In PowerShell, run `& "$env:ProgramFiles\Vein\vein-server.exe" doctor` for connection checks. Use an elevated terminal for the service's `devices` and `revoke ID` commands.
- **Check for updates** opens the release page. Run the new MSI to update in place. Upgrades keep access and sharing settings. Uninstall keeps pairings in `C:\ProgramData\Vein`. Revoke them first if the computer is changing hands.
- For many PCs: `msiexec /i vein-0.2.0-x64.msi /qn`. The options that `vein-server.exe --help` lists go in `HKLM\SOFTWARE\Vein`, text value `Options`. Changes take effect on service restart, which disconnects active devices.

## Build

The [build workflow](../../.github/workflows/build.yml) runs the native toolchain in a fresh Windows runner. Build the viewer with `GOOS=windows GOARCH=amd64 ./build.sh web` on Linux. Put `build/VeinViewer.exe` in the Windows checkout. Install Visual Studio C++ tools, Clang and a Windows SDK. In PowerShell run `.\tools\windows\blood.ps1 -Directory "$env:TEMP\vein-blood"` with a new directory, then `.\tools\windows\build.ps1` in the same shell. Copy the four programs in `build/win` back to Linux. `tools/msi.sh --have` uses Docker to package and extract-check the MSI and create the viewer ZIP.

For the existing libvirt development VM, use `tools/windows/new-vm.sh` and `tools/windows/core.sh setup` once, then `tools/windows/deploy.sh` and `tools/msi.sh`. Only run `tests/windows.ps1` on a disposable machine: it installs and uninstalls the service.
