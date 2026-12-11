#Requires -Version 7.0
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "sign_common.ps1")

$dir = Join-Path $script:DriversRoot "haotiandisplay"

Invoke-HaotianSignPackage `
    -DriverDir $dir `
    -CatalogPath (Join-Path $dir "haotiandisplay.cat") `
    -CatalogFiles @(
        (Join-Path $dir "haotiandisplay.inf")
    )
