# Destructive integration test: ONLY run in a disposable Windows guest/runner.
param(
    [Parameter(Mandatory=$true)][string]$Installer,
    [Parameter(Mandatory=$true)][string]$Previous,
    [switch]$DisposableGuest,
    [switch]$IsolatedDiscovery,
    [switch]$RequireSignatures
)
$ErrorActionPreference = 'Stop'
if (!$DisposableGuest) { throw 'Requires a disposable Windows guest' }
if ($IsolatedDiscovery) {
    # Explicit opt-in only. Never enable advertising on an ordinary CI runner.
    $addresses = @(Get-NetIPAddress -AddressState Preferred | Where-Object { $_.IPAddress -notmatch '^(127\.|::1$|fe80:)' })
    if ($addresses.Count -ne 1 -or $addresses[0].IPAddress -ne '192.0.2.15') {
        throw 'Discovery requires a private test NIC with only 192.0.2.15 and no access to the LAN'
    }
}
$server = Join-Path $env:ProgramFiles 'Vein\vein-server.exe'
$menu = [Environment]::GetFolderPath('CommonPrograms')
$version = (Get-Content -Raw "$PSScriptRoot\..\VERSION").Trim()
function Install([string]$file, [string]$action = '/i') {
    $path = (Resolve-Path $file).Path
    $log = Join-Path $env:TEMP 'vein-test-msi.log'
    $msi = Start-Process msiexec.exe -ArgumentList "$action `"$path`" /qn /norestart /L*v `"$log`"" -Wait -PassThru
    if ($msi.ExitCode -ne 0) {
        Select-String -Path $log -Pattern 'Return value 3' -Context 4,0
        throw "MSI $action failed: $($msi.ExitCode)"
    }
}
function Expect([bool]$ok, [string]$message) {
    if (!$ok) { throw $message }
}
function Check-ViewerZip {
    # The standalone viewer bypasses MSI installation. Verify that it ships
    # exactly the program (including its signature) and notices installed here.
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $path = "$PSScriptRoot\..\build\vein-$version-windows-viewer-x64.zip"
    $zip = [IO.Compression.ZipFile]::OpenRead($path)
    try {
        $files = 'VeinViewer.exe','LICENSE.txt','THIRD-PARTY-NOTICES.txt'
        Expect ($zip.Entries.Count -eq $files.Count) 'Unexpected standalone viewer contents'
        foreach ($file in $files) {
            $item = $zip.GetEntry($file)
            Expect ($null -ne $item) "Missing from viewer ZIP: $file"
            $stream = $item.Open()
            try {
                $hash = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash
            } finally { $stream.Dispose() }
            $installed = Join-Path (Split-Path $server) $file
            Expect ($hash -eq (Get-FileHash $installed -Algorithm SHA256).Hash) "ZIP and installed files differ: $file"
        }
    } finally { $zip.Dispose() }
    Write-Host 'Standalone viewer and notices match the installed files.'
}
function Wait-Listener([int]$port, [string]$address) {
    (Get-Service Vein).WaitForStatus('Running', '00:00:20')
    # The service starts a separate listener in the active console session.
    $end = [DateTime]::UtcNow.AddSeconds(20)
    do {
        $state = Get-ItemProperty 'HKLM:\SOFTWARE\Vein\Status' -ErrorAction SilentlyContinue
        if ($state.Port -eq $port -and [string]$state.Listen -eq $address) { break }
        Start-Sleep -Milliseconds 200
    } while ([DateTime]::UtcNow -lt $end)
    $report = & $server doctor
    $rc = $LASTEXITCODE
    Expect (!($report -match $old)) 'Diagnostics included the shared key'
    $detail = "Expected '$address' on UDP $port, registry '$($state.Listen)' on UDP $($state.Port), doctor exit $rc`: $($report -join ' ')"
    Expect ($state.Port -eq $port -and [string]$state.Listen -eq $address) $detail
    Expect ($rc -eq 0 -and [bool]($report -match "sharing, UDP $port\.")) $detail
    if ($address) {
        Expect ($report -contains "Listening on $address.") 'Incorrect live address'
    } else {
        Expect (!($report -match '^Listening on ')) 'Obsolete binding still visible'
    }
    Write-Host "Confirmed listener '$address' on UDP $port"
}
function Check-Stopped {
    $state = Get-ItemProperty 'HKLM:\SOFTWARE\Vein\Status' -ErrorAction SilentlyContinue
    Expect ($null -eq $state.Port -and $null -eq $state.Listen -and $null -eq $state.Published) 'Stale listener status'
    $report = & $server doctor
    Expect ($LASTEXITCODE -eq 1 -and [bool]($report -match 'stopped') -and !($report -match '^Listening on |^Discovery: published') -and
            !($report -match $old)) 'Stopped service diagnostics incorrect'
    $blocked = Start-Process $server -ArgumentList 'invite Disabled' -PassThru -Wait -WindowStyle Hidden
    Expect ($blocked.ExitCode -eq 1 -and !((& $server devices) -match 'Disabled$')) 'Invited a device while sharing was off'
}
function Check-Discovery([string]$mode) {
    $end = [DateTime]::UtcNow.AddSeconds(15)
    do {
        $report = & $server doctor
        if ($LASTEXITCODE -eq 0 -and $report -contains "Discovery: $mode.") { break }
        Start-Sleep -Milliseconds 300
    } while ([DateTime]::UtcNow -lt $end)
    Expect ($LASTEXITCODE -eq 0 -and $report -contains "Discovery: $mode.") "Expected discovery $mode"
    $env:VEIN_DISPOSABLE_INSTALL = $version
    $env:VEIN_DISPOSABLE_DISCOVERY = $mode
    try {
        & "$PSScriptRoot\..\build\viewer-tests.exe" '-test.v' '-test.run=^TestInstalledDiscovery$' '-test.timeout=30s'
        Expect ($LASTEXITCODE -eq 0) "Viewer search with discovery $mode failed"
    } finally {
        Remove-Item Env:VEIN_DISPOSABLE_DISCOVERY, Env:VEIN_DISPOSABLE_INSTALL
    }
}
# Read the address selector in the installed management window, without
# generating or copying any private QR code. Only use the test's own window.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class VeinPairWindow {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    private static extern IntPtr FindWindow(string cls, string title);
    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out int pid);
    [DllImport("user32.dll")]
    private static extern IntPtr GetDlgItem(IntPtr hwnd, int id);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    private static extern IntPtr SendMessageTimeout(IntPtr hwnd, uint msg, UIntPtr count, StringBuilder buffer,
                                                   uint flags, uint timeout, out UIntPtr result);
    public static string Address(int pid) {
        int owner;
        IntPtr window = FindWindow("VeinPair", null);
        if (window == IntPtr.Zero || GetWindowThreadProcessId(window, out owner) == 0 || owner != pid) return "";
        IntPtr selector = GetDlgItem(window, 111);
        if (selector == IntPtr.Zero) return "";
        var b = new StringBuilder(64);
        UIntPtr result;
        return SendMessageTimeout(selector, 13, (UIntPtr)64, b, 2, 1000, out result) == IntPtr.Zero ? "" : b.ToString();
    }
}
'@
function Check-Address([string]$expected) {
    $window = Start-Process (Join-Path (Split-Path $server) 'Vein.exe') -ArgumentList '--pair' -PassThru
    try {
        $end = [DateTime]::UtcNow.AddSeconds(8)
        do {
            $address = [VeinPairWindow]::Address($window.Id)
            if ($address -or $window.HasExited) { break }
            Start-Sleep -Milliseconds 100
        } while ([DateTime]::UtcNow -lt $end)
        Expect ($address -eq $expected) "Pairing window: expected '$expected', got '$address'"
        Write-Host "Confirmed pairing address '$address'"
    } finally {
        if (!$window.HasExited) { $window.Kill(); $window.WaitForExit() }
    }
}
Install $Previous
$old = & $server key
Expect ($old -match '^[0-9a-f]{64}$') 'Previous installation missing its key'
& $server off
Expect ($LASTEXITCODE -eq 0) 'Stop failed'
Install $Installer
if ($RequireSignatures) {
    $msiSignature = Get-AuthenticodeSignature $Installer
    Expect ($msiSignature.Status -eq 'Valid' -and $null -ne $msiSignature.TimeStamperCertificate) 'Untrusted installer'
    foreach ($file in 'vein-server.exe','Vein.exe','VeinViewer.exe','vein_core.dll') {
        $sig = Get-AuthenticodeSignature (Join-Path (Split-Path $server) $file)
        Expect ($sig.Status -eq 'Valid' -and $null -ne $sig.TimeStamperCertificate -and
                $sig.SignerCertificate.Thumbprint -eq $msiSignature.SignerCertificate.Thumbprint) "Untrusted file: $file"
    }
}
Expect ((Get-Service Vein).Status -eq 'Stopped') 'Update unexpectedly turned sharing on'
Expect ((& $server key) -eq $old) 'Upgrade lost previous pairing'
Expect ((& $server --version) -eq $version) 'Wrong installed version'
Check-ViewerZip
Check-Stopped
foreach ($shortcut in 'Vein','Vein Remote') {
    $link = Join-Path $menu "$shortcut.lnk"
    Expect (Test-Path $link) "Missing shortcut: $shortcut"
    $target = (New-Object -ComObject WScript.Shell).CreateShortcut($link).TargetPath
    Expect (Test-Path $target) "Broken shortcut: $shortcut"
    $program = if ($shortcut -eq 'Vein') { 'Vein.exe' } else { 'VeinViewer.exe' }
    Expect ($target -eq (Join-Path (Split-Path $server) $program)) "Wrong shortcut target: $shortcut"
}
$output = Join-Path $env:TEMP 'vein-test-viewer.txt'
$viewer = Start-Process (Join-Path (Split-Path $server) 'VeinViewer.exe') -ArgumentList '--version' -PassThru -Wait -RedirectStandardOutput $output
Expect ($viewer.ExitCode -eq 0 -and (Get-Content -Raw $output).Trim() -eq $version) 'Viewer failed to start or has wrong version'
Remove-Item $output
$settings = 'HKLM:\SOFTWARE\Vein'
Set-ItemProperty $settings -Name Options -Value '--listen 127.0.0.1 --port 4917'
& $server on
Expect ($LASTEXITCODE -eq 0) 'Start failed'
Wait-Listener 4917 '127.0.0.1'
Set-ItemProperty $settings -Name Options -Value '--listen ::1 --port 4918'
Wait-Listener 4917 '127.0.0.1'
Check-Address '127.0.0.1'
$env:VEIN_DISPOSABLE_INSTALL = $version
try {
    & "$PSScriptRoot\..\build\viewer-tests.exe" '-test.v' '-test.run=^TestInstalledViewer$' '-test.timeout=60s'
    Expect ($LASTEXITCODE -eq 0) 'Installed viewer and service did not interoperate'
} finally {
    Remove-Item Env:VEIN_DISPOSABLE_INSTALL
}
& $server off
Expect ($LASTEXITCODE -eq 0) 'Could not stop custom listener'
Check-Stopped
& $server on
Wait-Listener 4918 '::1'
Remove-ItemProperty $settings -Name Options
Wait-Listener 4918 '::1'
Check-Address '[::1]'
# Reopening an identical MSI can leave the current service running. Apply
# the pending settings explicitly and check the default listener before MSI repair.
& $server off
Expect ($LASTEXITCODE -eq 0) 'Could not stop IPv6 listener'
Check-Stopped
& $server on
Expect ($LASTEXITCODE -eq 0) 'Could not restore default listener'
Wait-Listener 4900 ''
if ($IsolatedDiscovery) {
    try {
        Set-ItemProperty $settings -Name Discoverable -Value 1 -Type DWord
        Check-Discovery 'published'
    } finally {
        Set-ItemProperty $settings -Name Discoverable -Value 0 -Type DWord
    }
    Check-Discovery 'off'
}
$invalid = Start-Process $server -ArgumentList 'invite --view-only' -PassThru -Wait -WindowStyle Hidden
Expect ($invalid.ExitCode -eq 2) 'Invitation without a name was accepted'
$phone = & $server invite TestPhone
$laptop = & $server invite TestLaptop --view-only
Expect ($phone -match '^[0-9a-f]{64}$' -and $laptop -match '^[0-9a-f]{64}$' -and $phone -ne $laptop) 'Invitation failed'
$devices = & $server devices
Expect ($null -ne ($devices | Where-Object { $_ -match 'view .*TestLaptop$' })) 'View permission missing'
$idLine = $devices | Where-Object { $_ -match 'control .*TestPhone$' } | Select-Object -Last 1
Expect ($idLine -match '^([a-f0-9]{16}) ') 'Control permission missing'
$idValue = $matches[1]
& $server revoke $idValue
Expect ($LASTEXITCODE -eq 0) 'Revoke failed'
Install $Installer
Wait-Listener 4900 ''
Install $Installer '/fa'
$devices = & $server devices
Expect (!($devices -match "^$idValue ") -and [bool]($devices -match 'view .*TestLaptop$')) 'Reinstall lost devices or undid revocation'
Expect ((Get-Service Vein).Status -eq 'Running') 'Reinstall stopped sharing'
Wait-Listener 4900 ''
& $server revoke legacy
Expect ($LASTEXITCODE -eq 0 -and !((& $server devices) -match '^legacy ')) 'Legacy revocation failed'
Install $Installer '/x'
Expect (!(Test-Path $server) -and !(Get-Service Vein -ErrorAction SilentlyContinue)) 'Uninstall left the service installed'
Expect (!(Test-Path "$menu\Vein.lnk") -and !(Test-Path "$menu\Vein Remote.lnk")) 'Uninstall left shortcuts behind'
Write-Host 'Upgrade, IPv4/IPv6 bindings, diagnostics, shortcuts, viewer launch, sharing state, per-device access, reinstall, repair and uninstall passed.'
