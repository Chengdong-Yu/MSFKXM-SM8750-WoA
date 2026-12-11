#Requires -Version 7.0
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "sign_common.ps1")

$dir     = Join-Path $script:DriversRoot "haotianbuttons"
$sysPath = Join-Path $dir "build\haotianbuttons.sys"

Invoke-HaotianSignPackage `
    -DriverDir $dir `
    -BinaryPath $sysPath `
    -CatalogPath (Join-Path $dir "haotianbuttons.cat") `
    -CatalogFiles @(
        (Join-Path $dir "haotianbuttons.inf"),
        $sysPath
    )
