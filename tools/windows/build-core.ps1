New-Item -ItemType Directory -Force C:\dev\vein | Out-Null; cd C:\dev\vein
tar.exe -xzf stage.tgz
cmd /c '"C:\dev\vs\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 && set' | % { if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($matches[1])" $matches[2] } }
$env:PATH='C:\dev\vs\VC\Tools\Llvm\x64\bin;C:\dev\blood\bin;'+$env:PATH; $env:BLOOD_CC='C:\dev\vs\VC\Tools\Llvm\x64\bin\clang.exe'
blood --version; (clang --version)[0]
& .\tools\windows\codec.ps1 -OutDir bench
cd bench; dir | select Name,Length | ft | out-string
$imp=(dir *.lib | select -First 1).Name
if ($imp) { cmd /c "clang -O2 -D_CRT_SECURE_NO_WARNINGS -I. ..\tests\bench\codec_bench.c $imp -o bench.exe 2>&1" | select -Last 12; "exit $LASTEXITCODE"; cmd /c '.\bench.exe 2>&1'; "exit $LASTEXITCODE"; dumpbin /dependents vein_core.dll | sls '\.dll' }
