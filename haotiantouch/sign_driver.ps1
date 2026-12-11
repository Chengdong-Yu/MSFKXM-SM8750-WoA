$ErrorActionPreference = "Stop"
$sysPath = "C:\Users\desktop\Documents\Claude\Haotian\drivers\haotiantouch\build\haotiantouch.sys"
$subject = "CN=Haotian UFS Test Signing Root"

$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject } | Select-Object -First 1
if (-not $cert) {
    throw "Existing test signing certificate '$subject' not found in Cert:\CurrentUser\My!"
}

Write-Host "Using existing trusted test cert: $($cert.Thumbprint)"
$sig = Set-AuthenticodeSignature -FilePath $sysPath -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signature Status: $($sig.Status) - $($sig.StatusMessage)"
if (-not $sig.SignerCertificate) {
    throw "Authenticode signing failed to attach SignerCertificate!"
}
Write-Host "Signed haotiantouch.sys size: $((Get-Item $sysPath).Length) bytes"
