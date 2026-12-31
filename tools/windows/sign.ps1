# Release job only. The PFX exists only in an ephemeral Windows runner.
param([ValidateSet('Programs','Installer')][string]$Stage = 'Programs')
$ErrorActionPreference = 'Stop'
Set-Location "$PSScriptRoot\..\.."
if (!$env:VEIN_WINDOWS_PFX -or !$env:VEIN_WINDOWS_PASSWORD) { throw 'Windows signing credentials are required.' }
$version = (Get-Content -Raw VERSION).Trim()
$files = if ($Stage -eq 'Programs') {
    'vein-server.exe','Vein.exe','VeinViewer.exe','vein_core.dll' | ForEach-Object { "build\win\$_" }
} else {
    "build\vein-$version-x64.msi"
}
$sdk = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
$tool = Get-ChildItem "$sdk\*\x64\signtool.exe" | Sort-Object FullName -Descending | Select-Object -First 1
if (!$tool) { throw 'Missing Windows SDK signing tools' }
$pfx = Join-Path $env:TEMP ("vein-" + [guid]::NewGuid() + ".pfx")
$cert = $null
try {
    [IO.File]::WriteAllBytes($pfx, [Convert]::FromBase64String($env:VEIN_WINDOWS_PFX))
    $password = ConvertTo-SecureString $env:VEIN_WINDOWS_PASSWORD -AsPlainText -Force
    $env:VEIN_WINDOWS_PFX = $env:VEIN_WINDOWS_PASSWORD = $null
    $cert = @(Import-PfxCertificate -FilePath $pfx -CertStoreLocation Cert:\CurrentUser\My -Password $password |
        Where-Object HasPrivateKey)
    if ($cert.Count -ne 1) { throw 'Expected one signing identity' }
    foreach ($file in $files) {
        & $tool.FullName sign /sha1 $cert[0].Thumbprint /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 $file
        if ($LASTEXITCODE) { throw "Signing failed: $file" }
        & $tool.FullName verify /pa /all /tw $file
        if ($LASTEXITCODE) { throw "Signature verification failed: $file" }
        $signature = Get-AuthenticodeSignature $file
        if ($signature.Status -ne 'Valid' -or !$signature.TimeStamperCertificate -or
            $signature.SignerCertificate.Thumbprint -ne $cert[0].Thumbprint) { throw "Untrusted signature: $file" }
    }
} finally {
    Remove-Item $pfx -Force -ErrorAction SilentlyContinue
    foreach ($identity in $cert) { Remove-Item -Path "Cert:\CurrentUser\My\$($identity.Thumbprint)" -DeleteKey -Force }
}
