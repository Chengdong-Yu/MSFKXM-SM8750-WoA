#Requires -Version 7.0
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "sign_common.ps1")

$dir = Join-Path $script:DriversRoot "haotianufs"
Invoke-HaotianSignPackage `
    -DriverDir $dir `
    -BinaryPath (Join-Path $dir "build\haotianufs.sys") `
    -CreateCertIfMissing `
    -ExportCerPath (Join-Path $dir "build\haotian_test_root.cer")
