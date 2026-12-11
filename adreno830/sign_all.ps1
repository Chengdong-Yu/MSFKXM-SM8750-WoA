$ErrorActionPreference = "Stop"

# Sign UMDs first so haotiangpu.cat hashes the signed DLLs
& (Join-Path $PSScriptRoot "haotiand3d11\sign_umd11.ps1")
& (Join-Path $PSScriptRoot "haotiand3d12\sign_umd.ps1")
& (Join-Path $PSScriptRoot "haotiangpu\sign_driver.ps1")
