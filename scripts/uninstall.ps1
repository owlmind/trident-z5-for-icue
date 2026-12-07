# SPDX-License-Identifier: GPL-2.0-or-later
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\uninstall.ps1 [-IcueDir <path>] [-RemoveData]
[CmdletBinding()]
param(
    [string]$IcueDir = "$env:ProgramFiles\Corsair\Corsair iCUE5 Software",
    [switch]$RemoveData
)
$ErrorActionPreference = 'Stop'
$ServiceName = 'TridentZ5ForIcue'

Get-Process -Name 'iCUE', 'iCUEDevicePluginHost' -ErrorAction SilentlyContinue | Stop-Process -Force
if (Get-Service $ServiceName -ErrorAction SilentlyContinue) {
    Stop-Service $ServiceName -Force          # puts the DIMMs back on their own effect
    sc.exe delete $ServiceName | Out-Null
}
Remove-Item (Join-Path $IcueDir 'plugins\TridentZ5ForIcue') -Recurse -Force -ErrorAction SilentlyContinue
Remove-Item (Join-Path $env:ProgramFiles 'TridentZ5ForIcue') -Recurse -Force -ErrorAction SilentlyContinue
Get-ChildItem Cert:\LocalMachine\Root, Cert:\LocalMachine\TrustedPublisher |
    Where-Object Subject -eq 'CN=TridentZ5ForIcue local plugin signing' | Remove-Item
if ($RemoveData) { Remove-Item (Join-Path $env:ProgramData 'TridentZ5ForIcue') -Recurse -Force -ErrorAction SilentlyContinue }
Write-Host 'Uninstalled.'
