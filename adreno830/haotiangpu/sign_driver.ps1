$ErrorActionPreference = "Stop"
$gpuDir    = $PSScriptRoot
$adrenoDir = Split-Path -Parent $gpuDir
$drvRoot   = Split-Path -Parent $adrenoDir
$sysPath = Join-Path $gpuDir "build\haotiangpu.sys"
$catPath = Join-Path $gpuDir "haotiangpu.cat"
$subject = "CN=Haotian UFS Test Signing Root"

$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject } | Select-Object -First 1
if (-not $cert) {
    throw "Existing test signing certificate '$subject' not found in Cert:\CurrentUser\My!"
}

Write-Host "Using existing trusted test cert: $($cert.Thumbprint)"
$sig = Set-AuthenticodeSignature -FilePath $sysPath -Certificate $cert -HashAlgorithm SHA256
Write-Host "haotiangpu.sys Signature Status: $($sig.Status) - $($sig.StatusMessage)"
if (-not $sig.SignerCertificate) {
    throw "Authenticode signing failed to attach SignerCertificate!"
}
Write-Host "Signed haotiangpu.sys size: $((Get-Item $sysPath).Length) bytes"

# Generate and sign haotiangpu.cat covering all files referenced by haotiangpu.inf
$staging = Join-Path $gpuDir "cat_stage"
if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
New-Item -ItemType Directory -Path $staging | Out-Null
$pkgFiles = @(
    (Join-Path $gpuDir "haotiangpu.inf"),
    $sysPath,
    (Join-Path $adrenoDir "haotiand3d11\build\haotiand3d11.dll"),
    (Join-Path $adrenoDir "haotiand3d12\build\haotiand3d12.dll"),
    (Join-Path $drvRoot "turnip\vulkan_freedreno.dll")
)
foreach ($f in $pkgFiles) {
    if (-not (Test-Path $f)) { throw "Missing package file for catalog: $f" }
    Copy-Item $f (Join-Path $staging (Split-Path -Leaf $f))
}
Write-Host "Generating haotiangpu.cat (Catalog v2)..."
$null = New-FileCatalog -Path $staging -CatalogFilePath $catPath -CatalogVersion 2.0
Remove-Item -Recurse -Force $staging

Write-Host "Signing haotiangpu.cat with $($cert.Thumbprint)..."
$csig = Set-AuthenticodeSignature -FilePath $catPath -Certificate $cert -HashAlgorithm SHA256
Write-Host "haotiangpu.cat Signature Status: $($csig.Status) - $($csig.StatusMessage)"
if (-not $csig.SignerCertificate) {
    throw "Authenticode signing failed for haotiangpu.cat!"
}
Write-Host "Signed haotiangpu.cat size: $((Get-Item $catPath).Length) bytes"
