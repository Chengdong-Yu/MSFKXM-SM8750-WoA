#Requires -Version 7.0
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "sign_common.ps1")

$dir     = Join-Path $script:DriversRoot "haotianwifi"
$sysPath = Join-Path $dir "build\haotianwifi.sys"

Invoke-HaotianSignPackage `
    -DriverDir $dir `
    -BinaryPath $sysPath `
    -CatalogPath (Join-Path $dir "haotianwifi.cat") `
    -CatalogFiles @(
        (Join-Path $dir "haotianwifi.inf"),
        $sysPath
    )
