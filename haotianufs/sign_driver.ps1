$ErrorActionPreference = "Stop"
$drvDir = "C:\Users\desktop\Documents\Claude\Haotian\drivers\haotianufs\build"
$sysPath = Join-Path $drvDir "haotianufs.sys"
$cerPath = Join-Path $drvDir "haotian_test_root.cer"

$subject = "CN=Haotian UFS Test Signing Root"
$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject } | Select-Object -First 1
if (-not $cert) {
    Write-Host "Creating self-signed code signing certificate..."
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $subject `
        -KeyAlgorithm RSA `
        -KeyLength 2048 `
        -HashAlgorithm SHA256 `
        -CertStoreLocation "Cert:\CurrentUser\My" `
        -NotAfter (Get-Date).AddYears(10)
}

Write-Host "Certificate Thumbprint: $($cert.Thumbprint)"
Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null

$sig = Set-AuthenticodeSignature -FilePath $sysPath -Certificate $cert -HashAlgorithm SHA256
Write-Host "Signature Status: $($sig.Status) - $($sig.StatusMessage)"
if ($sig.Status -notin @("Valid", "UnknownError")) {
    # Note: UnknownError / A certificate chain processed, but terminated in a root certificate which is not trusted by the trust provider
    # is expected on the host PC because we didn't pollute the host PC's LocalMachine Root store!
    Write-Host "Signer Certificate: $($sig.SignerCertificate.Subject)"
}
if (-not $sig.SignerCertificate) {
    throw "Authenticode signing failed to attach SignerCertificate!"
}
Write-Host "Signed haotianufs.sys size: $((Get-Item $sysPath).Length) bytes"
