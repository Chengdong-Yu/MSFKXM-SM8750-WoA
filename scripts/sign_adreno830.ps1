#Requires -Version 7.0
$ErrorActionPreference = "Stop"

# Sign UMDs first so haotiangpu.cat hashes the signed DLLs
& (Join-Path $PSScriptRoot "sign_haotiand3d11.ps1")
& (Join-Path $PSScriptRoot "sign_haotiand3d12.ps1")
& (Join-Path $PSScriptRoot "sign_haotiangpu.ps1")
