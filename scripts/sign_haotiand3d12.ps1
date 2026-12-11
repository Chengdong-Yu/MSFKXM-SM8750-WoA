#Requires -Version 7.0
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "sign_common.ps1")

$dir = Join-Path $script:DriversRoot "adreno830\haotiand3d12"
Invoke-HaotianSignPackage `
    -DriverDir $dir `
    -BinaryPath (Join-Path $dir "build\haotiand3d12.dll")
