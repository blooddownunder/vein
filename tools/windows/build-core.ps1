New-Item -ItemType Directory -Force C:\dev\vein | Out-Null; cd C:\dev\vein
tar.exe -xzf stage.tgz
cmd /c '"C:\dev\vs\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 && set' | % { if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($matches[1])" $matches[2] } }
$env:PATH='C:\dev\vs\VC\Tools\Llvm\x64\bin;C:\dev\blood\bin;'+$env:PATH; $env:BLOOD_CC='C:\dev\vs\VC\Tools\Llvm\x64\bin\clang.exe'
blood --version; (clang --version)[0]
# The C runtime goes into the DLL, so that a fresh Windows without the Visual C++ package can load it.
$env:CCC_OVERRIDE_OPTIONS='s/msvcrt/libcmt/ s/vcruntime/libvcruntime/'; $env:LINK='/NODEFAULTLIB:libucrt.lib /NODEFAULTLIB:msvcrt.lib /NODEFAULTLIB:vcruntime.lib'
New-Item -ItemType Directory -Force bench | Out-Null; cd libs\codec; '--- unit tests'; cmd /c 'blood test 2>&1' | select -Last 12; "exit $LASTEXITCODE"
'--- dll'; cmd /c 'blood build vein --emit cdylib --opt 3 --emit-header ..\..\bench\vein_core.h -o ..\..\bench\vein_core.dll 2>&1' | select -Last 8; "exit $LASTEXITCODE"
$env:CCC_OVERRIDE_OPTIONS=$env:LINK=$null; cd ..\..\bench; dir | select Name,Length | ft | out-string
$imp=(dir *.lib | select -First 1).Name
if ($imp) { cmd /c "clang -O2 -D_CRT_SECURE_NO_WARNINGS -I. ..\tests\bench\codec_bench.c $imp -o bench.exe 2>&1" | select -Last 12; "exit $LASTEXITCODE"; cmd /c '.\bench.exe 2>&1'; "exit $LASTEXITCODE"; dumpbin /dependents vein_core.dll | sls '\.dll' }
