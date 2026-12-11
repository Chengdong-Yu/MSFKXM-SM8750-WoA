#Requires -Version 7.0
$ErrorActionPreference = "Stop"

$script:HaotianCertSubject = "CN=Haotian UFS Test Signing Root"
$script:RepoRoot = Split-Path -Parent $PSScriptRoot
$script:DriversRoot = Join-Path $script:RepoRoot "drivers"

function Get-HaotianSigningCert {
    param(
        [switch]$CreateIfMissing,
        [string]$ExportCerPath = ""
    )
    $cert = Get-ChildItem Cert:\CurrentUser\My |
        Where-Object { $_.Subject -eq $script:HaotianCertSubject } |
        Select-Object -First 1

    if (-not $cert) {
        if (-not $CreateIfMissing) {
            throw "Existing test signing certificate '$($script:HaotianCertSubject)' not found in Cert:\CurrentUser\My!"
        }
        Write-Host "Creating self-signed code signing certificate..."
        $cert = New-SelfSignedCertificate `
            -Type CodeSigningCert `
            -Subject $script:HaotianCertSubject `
            -KeyAlgorithm RSA `
            -KeyLength 2048 `
            -HashAlgorithm SHA256 `
            -CertStoreLocation "Cert:\CurrentUser\My" `
            -NotAfter (Get-Date).AddYears(10)
    }

    Write-Host "Using existing trusted test cert: $($cert.Thumbprint)"
    if ($ExportCerPath) {
        Export-Certificate -Cert $cert -FilePath $ExportCerPath -Force | Out-Null
    }
    return $cert
}

function Invoke-HaotianSignFile {
    param(
        [Parameter(Mandatory)][string]$FilePath,
        [Parameter(Mandatory)][System.Security.Cryptography.X509Certificates.X509Certificate2]$Certificate
    )
    if (-not (Test-Path $FilePath)) {
        throw "Missing file to sign: $FilePath"
    }
    $sig = Set-AuthenticodeSignature -FilePath $FilePath -Certificate $Certificate -HashAlgorithm SHA256
    $leaf = Split-Path -Leaf $FilePath
    Write-Host "$leaf Signature Status: $($sig.Status) - $($sig.StatusMessage)"
    if (-not $sig.SignerCertificate) {
        throw "Authenticode signing failed to attach SignerCertificate for $FilePath!"
    }
    Write-Host "Signed $leaf size: $((Get-Item $FilePath).Length) bytes"
}

function Invoke-HaotianSignPackage {
    param(
        [Parameter(Mandatory)][string]$DriverDir,
        [string]$BinaryPath = "",
        [string]$CatalogPath = "",
        [string[]]$CatalogFiles = @(),
        [switch]$CreateCertIfMissing,
        [string]$ExportCerPath = ""
    )
    $cert = Get-HaotianSigningCert -CreateIfMissing:$CreateCertIfMissing -ExportCerPath $ExportCerPath

    if ($BinaryPath) {
        Invoke-HaotianSignFile -FilePath $BinaryPath -Certificate $cert
    }

    if ($CatalogPath) {
        if ($CatalogFiles.Count -eq 0) {
            throw "CatalogFiles must be non-empty when CatalogPath is specified."
        }
        $staging = Join-Path $DriverDir "cat_stage"
        if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
        New-Item -ItemType Directory -Path $staging | Out-Null
        try {
            foreach ($f in $CatalogFiles) {
                if (-not (Test-Path $f)) { throw "Missing package file for catalog: $f" }
                Copy-Item $f (Join-Path $staging (Split-Path -Leaf $f))
            }
            $catLeaf = Split-Path -Leaf $CatalogPath
            Write-Host "Generating $catLeaf (Catalog v2)..."
            $null = New-FileCatalog -Path $staging -CatalogFilePath $CatalogPath -CatalogVersion 2.0
        } finally {
            if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
        }
        Invoke-HaotianSignFile -FilePath $CatalogPath -Certificate $cert
    }
}
