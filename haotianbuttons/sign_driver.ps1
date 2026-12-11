$ErrorActionPreference = "Stop"
$dir = "C:\Users\desktop\Documents\Claude\Haotian\drivers\haotianbuttons"
$sysPath = Join-Path $dir "build\haotianbuttons.sys"
$catPath = Join-Path $dir "haotianbuttons.cat"
$subject = "CN=Haotian UFS Test Signing Root"

$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject } | Select-Object -First 1
if (-not $cert) { throw "Test signing certificate '$subject' not found!" }

Write-Host "Using existing trusted test cert: $($cert.Thumbprint)"
$sig = Set-AuthenticodeSignature -FilePath $sysPath -Certificate $cert -HashAlgorithm SHA256
if (-not $sig.SignerCertificate) { throw "Authenticode signing failed for haotianbuttons.sys!" }
Write-Host "Signed haotianbuttons.sys size: $((Get-Item $sysPath).Length) bytes"

$staging = Join-Path $dir "cat_stage"
if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
New-Item -ItemType Directory -Path $staging | Out-Null
Copy-Item (Join-Path $dir "haotianbuttons.inf") (Join-Path $staging "haotianbuttons.inf")
Copy-Item $sysPath (Join-Path $staging "haotianbuttons.sys")
$null = New-FileCatalog -Path $staging -CatalogFilePath $catPath -CatalogVersion 2.0
Remove-Item -Recurse -Force $staging

$csig = Set-AuthenticodeSignature -FilePath $catPath -Certificate $cert -HashAlgorithm SHA256
if (-not $csig.SignerCertificate) { throw "Authenticode signing failed for haotianbuttons.cat!" }
Write-Host "Signed haotianbuttons.cat size: $((Get-Item $catPath).Length) bytes"
