#Requires -Version 7.0
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "sign_common.ps1")

$dir = Join-Path $script:DriversRoot "haotiantouch"
Invoke-HaotianSignPackage `
    -DriverDir $dir `
    -BinaryPath (Join-Path $dir "build\haotiantouch.sys")
