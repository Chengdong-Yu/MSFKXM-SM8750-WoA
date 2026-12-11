#Requires -Version 7.0
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "sign_common.ps1")

$dir     = Join-Path $script:DriversRoot "haotiansoc"
$sysPath = Join-Path $dir "build\haotiansoc.sys"

Invoke-HaotianSignPackage `
    -DriverDir $dir `
    -BinaryPath $sysPath `
    -CatalogPath (Join-Path $dir "haotiansoc.cat") `
    -CatalogFiles @(
        (Join-Path $dir "haotiansoc.inf"),
        $sysPath
    )
