# Native x64 build. Call from a clean checkout with the Windows viewer
# (built on Linux with GOOS=windows GOARCH=amd64 ./build.sh web) in build\.
param([switch]$UseBench, [string]$VisualStudio)
$ErrorActionPreference = 'Stop'
Set-Location "$PSScriptRoot\..\.."
function Check([string]$step) {
    if ($LASTEXITCODE -ne 0) { throw "$step failed: exit $LASTEXITCODE" }
}
if (!$VisualStudio) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $VisualStudio = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$VisualStudio) { throw 'Install the Visual Studio C++ build tools and a Windows SDK.' }
}
$vars = Join-Path $VisualStudio 'VC\Auxiliary\Build\vcvars64.bat'
cmd.exe /d /c "`"$vars`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($matches[1])" $matches[2] }
}
Check 'Visual Studio environment'
$env:PATH = "$VisualStudio\VC\Tools\Llvm\x64\bin;$env:PATH"
$env:BLOOD_CC = (Get-Command clang.exe).Source
$release = (Get-Content -Raw VERSION).Trim()
if ($release -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid VERSION' }
$v = $release.Split('.')
$out = (New-Item -ItemType Directory -Force build\win).FullName
if (!(Test-Path build\VeinViewer.exe)) { throw 'Missing build\VeinViewer.exe' }
if ($UseBench) {
    $core = (Resolve-Path bench).Path
} else {
    & "$PSScriptRoot\codec.ps1" -OutDir build\win-codec
    $core = (Resolve-Path build\win-codec).Path
}
$lib = @(Get-ChildItem $core -Filter '*.lib')
if ($lib.Count -ne 1) { throw 'Expected one codec import library' }
Copy-Item -Force "$core\vein_core.dll",build\VeinViewer.exe $out
Set-Content -Path "$out\version.h" -Encoding Ascii -Value "#define VEIN_RELEASE `"$release`""
Push-Location servers\windows\app
try {
    foreach ($kind in 'server', 'app') {
        llvm-rc.exe /D "V1=$($v[0])" /D "V2=$($v[1])" /D "V3=$($v[2])" /FO "$out\$kind.res" "$kind.rc"
        Check "$kind resources"
    }
} finally { Pop-Location }
$flags = '-std=gnu11 -O2 -Wall -Wextra -Wno-missing-field-initializers -fms-runtime-lib=static -D_CRT_SECURE_NO_WARNINGS -DUNICODE -D_UNICODE -Iservers/windows -Ilibs/server -Ilibs/common -Ithird_party' -split ' '
$flags += @('-include', "$out\version.h", "-I$core", 'libs/server/devices.c', 'libs/server/plat.c')
$libs = 'ws2_32 bcrypt winmm user32 gdi32 advapi32 ole32 uuid dxgi dxguid d3d11 windowscodecs shell32 wtsapi32 userenv' -split ' ' | ForEach-Object { "-l$_" }
$server = 'libs/server/server.c libs/server/nv12.c libs/common/seal_sys.c libs/common/crypt_win.c libs/server/videnc_none.c servers/windows/main.c servers/windows/screen.c servers/windows/input.c servers/windows/sound.c servers/windows/clip.c servers/windows/discovery.c' -split ' '
clang.exe @flags @server "$out\server.res" $lib[0].FullName @libs -o "$out\vein-server.exe"
Check 'Sharing service'
$libs += @('-loleaut32', '-ld3dcompiler', '-lcomctl32', '-ldwmapi', '-liphlpapi')
$window = 'servers/windows/app/app.c servers/windows/app/pair.c servers/windows/app/blood.c servers/windows/app/draw.c third_party/qrcodegen/qrcodegen.c' -split ' '
clang.exe @flags @window "$out\app.res" @libs '-Wl,/subsystem:windows' '-Wl,/manifest:no' -o "$out\Vein.exe"
Check 'Sharing window'
if ((& "$out\vein-server.exe" --version) -ne $release) { throw 'Server version mismatch' }
foreach ($file in 'vein-server.exe','Vein.exe','VeinViewer.exe','vein_core.dll') {
    $deps = dumpbin.exe /dependents "$out\$file"
    Check "$file imports"
    $deps | Select-String '\.dll'
    if ($deps -match '^\s*(MSVCP|VCRUNTIME)\d+.*\.dll') { throw "$file needs a separate Visual C++ runtime" }
}
