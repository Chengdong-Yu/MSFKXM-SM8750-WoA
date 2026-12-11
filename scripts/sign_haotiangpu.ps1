#Requires -Version 7.0
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "sign_common.ps1")

$adrenoDir = Join-Path $script:DriversRoot "adreno830"
$gpuDir    = Join-Path $adrenoDir "haotiangpu"
$sysPath   = Join-Path $gpuDir "build\haotiangpu.sys"

Invoke-HaotianSignPackage `
    -DriverDir $gpuDir `
    -BinaryPath $sysPath `
    -CatalogPath (Join-Path $gpuDir "haotiangpu.cat") `
    -CatalogFiles @(
        (Join-Path $gpuDir "haotiangpu.inf"),
        $sysPath,
        (Join-Path $adrenoDir "haotiand3d11\build\haotiand3d11.dll"),
        (Join-Path $adrenoDir "haotiand3d12\build\haotiand3d12.dll"),
        (Join-Path $script:DriversRoot "turnip\vulkan_freedreno.dll")
    )
