$ErrorActionPreference='Stop'
New-Item -ItemType Directory -Force C:\dev,C:\dev\dl | Out-Null; cd C:\dev\dl
curl.exe -sSfL -o vs_BuildTools.exe https://aka.ms/vs/17/release/vs_BuildTools.exe
"signature: " + (Get-AuthenticodeSignature vs_BuildTools.exe).Status + " " + (Get-AuthenticodeSignature vs_BuildTools.exe).SignerCertificate.Subject.Split(',')[0]
if ((Get-AuthenticodeSignature vs_BuildTools.exe).Status -ne 'Valid') { throw 'bad signature' }
$p = Start-Process .\vs_BuildTools.exe -Wait -PassThru -ArgumentList '--quiet','--wait','--norestart','--nocache','--installPath','C:\dev\vs','--add','Microsoft.VisualStudio.Component.VC.Tools.x86.x64','--add','Microsoft.VisualStudio.Component.Windows11SDK.22621','--add','Microsoft.VisualStudio.Component.VC.Llvm.Clang'
"build tools exit " + $p.ExitCode
$v='0.0.27'
$u="https://github.com/anomalyco/blood/releases/download/v$v"
curl.exe -sSfL -o blood.zip "$u/blood-$v-windows-x86_64.zip"; curl.exe -sSfL -o SUMS.txt "$u/SHA256SUMS.txt"
$want = ((Select-String 'windows-x86_64.zip' SUMS.txt).Line -split '\s+')[0]; $got=(Get-FileHash blood.zip -Algorithm SHA256).Hash.ToLower()
"blood checksum ok: " + ($want -eq $got); if ($want -ne $got -or $got -ne '38552892462cdf22eb3e1cf50a91ad9946105e298c2b87b2864ae0acc6eb0051') { throw 'checksum' }
Expand-Archive -Force blood.zip C:\dev\blood
Get-ChildItem C:\dev\blood -Recurse -Depth 2 | select -First 20 -Expand FullName
Get-ChildItem C:\dev\vs\VC\Tools\Llvm\x64\bin -Filter *l*.exe -ea 0 | ? Name -match '^(clang|lld-link|clang-cl)\.exe$' | select -Expand FullName
Get-PSDrive C | select -Expand Free
