$ErrorActionPreference = "Stop"
$wifiDir = "C:\Users\desktop\Documents\Claude\Haotian\drivers\haotianwifi"
$sysPath = Join-Path $wifiDir "build\haotianwifi.sys"
$catPath = Join-Path $wifiDir "haotianwifi.cat"
$subject = "CN=Haotian UFS Test Signing Root"

$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject } | Select-Object -First 1
if (-not $cert) {
    throw "Existing test signing certificate '$subject' not found in Cert:\CurrentUser\My!"
}

Write-Host "Using existing trusted test cert: $($cert.Thumbprint)"
$sig = Set-AuthenticodeSignature -FilePath $sysPath -Certificate $cert -HashAlgorithm SHA256
Write-Host "haotianwifi.sys Signature Status: $($sig.Status) - $($sig.StatusMessage)"
if (-not $sig.SignerCertificate) {
    throw "Authenticode signing failed to attach SignerCertificate!"
}
Write-Host "Signed haotianwifi.sys size: $((Get-Item $sysPath).Length) bytes"

# Generate and sign haotianwifi.cat covering haotianwifi.inf + haotianwifi.sys
$staging = Join-Path $wifiDir "cat_stage"
if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
New-Item -ItemType Directory -Path $staging | Out-Null
foreach ($f in @((Join-Path $wifiDir "haotianwifi.inf"), $sysPath)) {
    if (-not (Test-Path $f)) { throw "Missing package file for catalog: $f" }
    Copy-Item $f (Join-Path $staging (Split-Path -Leaf $f))
}
Write-Host "Generating haotianwifi.cat (Catalog v2)..."
$null = New-FileCatalog -Path $staging -CatalogFilePath $catPath -CatalogVersion 2.0
Remove-Item -Recurse -Force $staging

Write-Host "Signing haotianwifi.cat with $($cert.Thumbprint)..."
$csig = Set-AuthenticodeSignature -FilePath $catPath -Certificate $cert -HashAlgorithm SHA256
Write-Host "haotianwifi.cat Signature Status: $($csig.Status) - $($csig.StatusMessage)"
if (-not $csig.SignerCertificate) {
    throw "Authenticode signing failed for haotianwifi.cat!"
}
Write-Host "Signed haotianwifi.cat size: $((Get-Item $catPath).Length) bytes"
