# Fetch a pinned compiler into a fresh directory. Useful in CI and offline VMs.
param([Parameter(Mandatory=$true)][string]$Directory, [string]$Archive)
$ErrorActionPreference = 'Stop'
$version = '0.0.30'
$sha = 'cd2afe5aeeb4a63d72cf7800b27bb349a99b069ddbae7592852778dbf9fddbec'
$fresh = !$Archive
if (Test-Path $Directory) { throw "Choose a new compiler directory: $Directory" }
if ($fresh) { $Archive = "$Directory.zip" }
try {
    if ($fresh) {
        curl.exe -fsSL --retry 3 -o $Archive "https://github.com/anomalyco/blood/releases/download/v$version/blood-$version-windows-x86_64.zip"
        if ($LASTEXITCODE) { throw 'Blood download failed' }
    }
    if ((Get-FileHash $Archive -Algorithm SHA256).Hash -ne $sha) { throw 'Wrong Blood distribution checksum' }
    Expand-Archive -LiteralPath $Archive -DestinationPath $Directory
} finally {
    if ($fresh) { Remove-Item -Force -ErrorAction SilentlyContinue $Archive }
}
$exe = Get-ChildItem $Directory -Recurse -Filter blood.exe | Select-Object -First 1
if (!$exe) { throw 'Compiler is missing' }
$env:PATH = "$($exe.DirectoryName);$env:PATH"
$env:BLOOD_TOOLCHAIN = 'local'
if ($env:GITHUB_PATH) { Add-Content -Encoding UTF8 $env:GITHUB_PATH $exe.DirectoryName }
blood --version
if ($LASTEXITCODE) { throw 'Could not start Blood' }
