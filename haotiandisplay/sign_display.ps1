$ErrorActionPreference = "Stop"
$dir     = "C:\Users\desktop\Documents\Claude\Haotian\drivers\haotiandisplay"
$catPath = Join-Path $dir "haotiandisplay.cat"
$subject = "CN=Haotian UFS Test Signing Root"

$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject } | Select-Object -First 1
if (-not $cert) {
    throw "Existing test signing certificate '$subject' not found in Cert:\CurrentUser\My!"
}

$staging = Join-Path $dir "cat_stage"
if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
New-Item -ItemType Directory -Path $staging | Out-Null
Copy-Item (Join-Path $dir "haotiandisplay.inf") (Join-Path $staging "haotiandisplay.inf")

Write-Host "Generating haotiandisplay.cat (Catalog v2)..."
$null = New-FileCatalog -Path $staging -CatalogFilePath $catPath -CatalogVersion 2.0
Remove-Item -Recurse -Force $staging

Write-Host "Signing haotiandisplay.cat with $($cert.Thumbprint)..."
$sig = Set-AuthenticodeSignature -FilePath $catPath -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signature Status: $($sig.Status) - $($sig.StatusMessage)"
if (-not $sig.SignerCertificate) {
    throw "Authenticode signing failed to attach SignerCertificate!"
}
Write-Host "Signed haotiandisplay.cat size: $((Get-Item $catPath).Length) bytes"
