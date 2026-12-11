#Requires -Version 7.0
$ErrorActionPreference = "Stop"

& (Join-Path $PSScriptRoot "sign_adreno830.ps1")
& (Join-Path $PSScriptRoot "sign_haotianbuttons.ps1")
& (Join-Path $PSScriptRoot "sign_haotiandisplay.ps1")
& (Join-Path $PSScriptRoot "sign_haotiansoc.ps1")
& (Join-Path $PSScriptRoot "sign_haotiantouch.ps1")
& (Join-Path $PSScriptRoot "sign_haotianufs.ps1")
& (Join-Path $PSScriptRoot "sign_haotianwifi.ps1")
