$ErrorActionPreference = "Stop"
$dir = "C:\Users\desktop\Documents\Claude\Haotian\drivers\haotiansoc"
$sysPath = Join-Path $dir "build\haotiansoc.sys"
$catPath = Join-Path $dir "haotiansoc.cat"
$subject = "CN=Haotian UFS Test Signing Root"

$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject } | Select-Object -First 1
if (-not $cert) { throw "Test signing certificate '$subject' not found!" }

Write-Host "Using existing trusted test cert: $($cert.Thumbprint)"
$sig = Set-AuthenticodeSignature -FilePath $sysPath -Certificate $cert -HashAlgorithm SHA256
if (-not $sig.SignerCertificate) { throw "Authenticode signing failed for haotiansoc.sys!" }
Write-Host "Signed haotiansoc.sys size: $((Get-Item $sysPath).Length) bytes"

$staging = Join-Path $dir "cat_stage"
if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
New-Item -ItemType Directory -Path $staging | Out-Null
Copy-Item (Join-Path $dir "haotiansoc.inf") (Join-Path $staging "haotiansoc.inf")
Copy-Item $sysPath (Join-Path $staging "haotiansoc.sys")
$null = New-FileCatalog -Path $staging -CatalogFilePath $catPath -CatalogVersion 2.0
Remove-Item -Recurse -Force $staging

$csig = Set-AuthenticodeSignature -FilePath $catPath -Certificate $cert -HashAlgorithm SHA256
if (-not $csig.SignerCertificate) { throw "Authenticode signing failed for haotiansoc.cat!" }
Write-Host "Signed haotiansoc.cat size: $((Get-Item $catPath).Length) bytes"
