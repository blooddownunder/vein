# Builds vein-server.exe and Vein.exe from C:\dev\vein with the codec from C:\dev\vein\bench.
Stop-Service Vein -ea 0; cd C:\dev\vein; New-Item -ItemType Directory -Force out | Out-Null
tar.exe -xzf src.tgz
cmd /c '"C:\dev\vs\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 && set' | % { if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($matches[1])" $matches[2] } }
$env:PATH='C:\dev\vs\VC\Tools\Llvm\x64\bin;'+$env:PATH
$v=(gc VERSION).Trim().Split('.'); $ver="/D V1=$($v[0]) /D V2=$($v[1]) /D V3=$($v[2])"
# The C runtime goes into the programs: a fresh Windows has no Visual C++ package.
$flags='-std=gnu11 -O2 -Wall -Wextra -Wno-missing-field-initializers -municode -D_CRT_SECURE_NO_WARNINGS -DUNICODE -D_UNICODE -Iservers/windows -Ilibs/server -Ilibs/common -Ithird_party'
$lib=(dir bench\*.lib | select -First 1).FullName
$libs='ws2_32 bcrypt winmm user32 gdi32 advapi32 ole32 uuid dxgi dxguid d3d11 windowscodecs shell32 wtsapi32 userenv' -split ' ' | % { "-l$_" }
cmd /c "cd servers\windows\app && llvm-rc $ver /FO ..\..\..\out\server.res server.rc 2>&1 && llvm-rc $ver /FO ..\..\..\out\app.res app.rc 2>&1"; "resources $LASTEXITCODE"
cmd /c "clang $flags -Ibench libs/server/server.c libs/server/plat.c libs/server/nv12.c libs/common/seal_sys.c libs/common/crypt_win.c libs/server/videnc_none.c servers/windows/main.c servers/windows/screen.c servers/windows/input.c servers/windows/sound.c servers/windows/clip.c out/server.res $lib $libs -o out\vein-server.exe 2>&1" | select -First 90
"server $LASTEXITCODE"
Get-Process Vein -ea 0 | ? { $_.Path -eq 'C:\dev\vein\out\Vein.exe' } | Stop-Process -Force
$libs='user32 gdi32 advapi32 ole32 oleaut32 uuid dxgi dxguid d3d11 d3dcompiler windowscodecs shell32 comctl32 dwmapi iphlpapi ws2_32' -split ' ' | % { "-l$_" }
cmd /c "clang $flags servers/windows/app/app.c servers/windows/app/pair.c servers/windows/app/blood.c servers/windows/app/draw.c third_party/qrcodegen/qrcodegen.c out/app.res $libs -Wl,/subsystem:windows -Wl,/manifest:no -o out\Vein.exe 2>&1" | select -First 90
"window $LASTEXITCODE"
copy -Force bench\vein_core.dll out\ ; dir out | select Name,Length | ft | out-string
foreach ($f in 'vein-server.exe','Vein.exe') { (dumpbin /dependents "out\$f" | sls '\.dll' | % { $_.Line.Trim() }) -join ' ' }
Start-Service Vein -ea 0; Get-Service Vein -ea 0 | select -expand Status
