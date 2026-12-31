# Call after vcvars64.bat, with Blood and LLVM on PATH.
param([Parameter(Mandatory=$true)][string]$OutDir)
$ErrorActionPreference = 'Stop'
$core = (New-Item -ItemType Directory -Force $OutDir).FullName
$driver, $cc = $env:BLOOD_WIN_DIRECT_LLD, $env:BLOOD_CC
clang.exe -O2 -fms-runtime-lib=static "$PSScriptRoot\static-clang.c" -o "$core\static-clang.exe"
if ($LASTEXITCODE) { throw 'Could not build the static CRT driver' }
Push-Location "$PSScriptRoot\..\..\libs\codec"
try {
    $env:BLOOD_WIN_DIRECT_LLD = '0'
    $env:BLOOD_CC = "$core\static-clang.exe"
    blood test
    if ($LASTEXITCODE) { throw 'Codec tests failed' }
    blood build vein --emit cdylib --opt 3 --emit-header "$core\vein_core.h" -o "$core\vein_core.dll"
    if ($LASTEXITCODE) { throw 'Codec DLL failed' }
} finally {
    $env:BLOOD_WIN_DIRECT_LLD, $env:BLOOD_CC = $driver, $cc
    Pop-Location
}
