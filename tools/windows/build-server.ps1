# Compatibility entry point for the dedicated development VM.
$ErrorActionPreference = 'Stop'
Set-Location C:\dev\vein
tar.exe -xzf src.tgz
if ($LASTEXITCODE) { throw 'Source extraction failed' }
& .\tools\windows\build.ps1 -UseBench -VisualStudio C:\dev\vs
New-Item -ItemType Directory -Force out | Out-Null
Copy-Item -Force build\win\*.exe,build\win\*.dll out\
