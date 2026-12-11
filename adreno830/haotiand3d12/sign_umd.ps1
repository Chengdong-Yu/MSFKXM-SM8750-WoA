$ErrorActionPreference = "Stop"
$subject = "CN=Haotian UFS Test Signing Root"
$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject } | Select-Object -First 1
if (-not $cert) { throw "Cert '$subject' not found!" }

foreach ($p in @(
    (Join-Path $PSScriptRoot "build\haotiand3d12.dll")
)) {
    $sig = Set-AuthenticodeSignature -FilePath $p -Certificate $cert -HashAlgorithm SHA256
    Write-Host "$p -> $($sig.Status) ($((Get-Item $p).Length) bytes)"
    if (-not $sig.SignerCertificate) { throw "Signing failed for $p" }
}
