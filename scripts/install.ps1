# SPDX-License-Identifier: GPL-2.0-or-later
#
# Installs tz5svc (SMBus service) and the iCUE plugin. Run from an elevated
# Windows PowerShell in the extracted package folder:
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\install.ps1 [-IcueDir <path>]
#
# Lighting writes stay OFF after install (EnableWrites=0 in
# %ProgramData%\TridentZ5ForIcue\service.ini). See README.md.
[CmdletBinding()]
param(
    [string]$IcueDir = "$env:ProgramFiles\Corsair\Corsair iCUE5 Software"
)
$ErrorActionPreference = 'Stop'

$ServiceName = 'TridentZ5ForIcue'
$Src         = $PSScriptRoot
$SvcDir      = Join-Path $env:ProgramFiles 'TridentZ5ForIcue'
$DataDir     = Join-Path $env:ProgramData 'TridentZ5ForIcue'
$PluginDir   = Join-Path $IcueDir 'plugins\TridentZ5ForIcue'
$CertSubject = 'CN=TridentZ5ForIcue local plugin signing'

function Fail($msg) { Write-Host "ERROR: $msg" -ForegroundColor Red; exit 1 }

# --- checks --------------------------------------------------------------
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Fail 'run this script from an elevated (administrator) PowerShell.' }
if (-not (Test-Path (Join-Path $env:ProgramFiles 'PawnIO\PawnIOLib.dll'))) {
    Fail 'PawnIO is not installed. Install it from https://pawnio.eu first.'
}
if (-not (Test-Path (Join-Path $IcueDir 'plugins'))) { Fail "iCUE plugins folder not found under '$IcueDir'. Pass -IcueDir." }
foreach ($f in 'tz5svc.exe', 'TridentZ5ForIcue.dll', 'images\dimm\device_view.png') {
    if (-not (Test-Path (Join-Path $Src $f))) { Fail "missing $f in $Src" }
}
$modules = @('SmbusI801.bin', 'SmbusPIIX4.bin') | Where-Object { Test-Path (Join-Path $Src $_) }
if (-not $modules) { Fail 'copy SmbusPIIX4.bin (AMD) and/or SmbusI801.bin (Intel) next to this script. Get them from https://github.com/namazso/PawnIO.Modules/releases or from the OpenRGB 1.0 Windows folder.' }

# --- stop what uses the files --------------------------------------------
Write-Host 'Stopping iCUE and the service...'
Get-Process -Name 'iCUE', 'iCUEDevicePluginHost' -ErrorAction SilentlyContinue | Stop-Process -Force
if (Get-Service $ServiceName -ErrorAction SilentlyContinue) { Stop-Service $ServiceName -Force }

# --- service -------------------------------------------------------------
New-Item -ItemType Directory -Force $SvcDir, $DataDir | Out-Null
Copy-Item (Join-Path $Src 'tz5svc.exe') $SvcDir -Force
foreach ($m in $modules) { Copy-Item (Join-Path $Src $m) $SvcDir -Force }

# Settings folder: administrators/SYSTEM write, users read (the plugin reads plugin.ini).
icacls $DataDir /inheritance:r /grant:r 'SYSTEM:(OI)(CI)F' 'Administrators:(OI)(CI)F' 'Users:(OI)(CI)RX' | Out-Null
foreach ($ini in 'service', 'plugin') {
    $target = Join-Path $DataDir "$ini.ini"
    if (-not (Test-Path $target)) { Copy-Item (Join-Path $Src "$ini.example.ini") $target }
}

$bin = '"' + (Join-Path $SvcDir 'tz5svc.exe') + '"'
if (Get-Service $ServiceName -ErrorAction SilentlyContinue) {
    sc.exe config $ServiceName binPath= $bin start= auto | Out-Null
} else {
    New-Service -Name $ServiceName -BinaryPathName $bin -StartupType Automatic `
        -DisplayName 'Trident Z5 RGB for iCUE' -Description 'SMBus access for the Trident Z5 RGB iCUE plugin.' | Out-Null
}
Start-Service $ServiceName

# --- plugin: sign with a one-time certificate ----------------------------
# iCUE only loads plugin DLLs with an Authenticode signature Windows trusts.
# Same approach as msi-gpu-for-icue: create a code-signing certificate, sign,
# delete the private key at once, trust only the public part.
Write-Host 'Signing the plugin...'
Get-ChildItem Cert:\LocalMachine\Root, Cert:\LocalMachine\TrustedPublisher |
    Where-Object Subject -eq $CertSubject | Remove-Item
$stage = Join-Path $SvcDir 'staging'
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item (Join-Path $Src 'TridentZ5ForIcue.dll') $stage -Force
$cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $CertSubject -CertStoreLocation Cert:\LocalMachine\My `
    -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddYears(10)
try {
    $sig = Set-AuthenticodeSignature (Join-Path $stage 'TridentZ5ForIcue.dll') $cert -HashAlgorithm SHA256
    $cer = Join-Path $stage 'signing.cer'
    Export-Certificate -Cert $cert -FilePath $cer | Out-Null
    Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
    Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
} finally {
    Remove-Item "Cert:\LocalMachine\My\$($cert.Thumbprint)" -DeleteKey   # nobody can sign with it again
}

New-Item -ItemType Directory -Force (Join-Path $PluginDir 'images\dimm') | Out-Null
Move-Item (Join-Path $stage 'TridentZ5ForIcue.dll') $PluginDir -Force
Copy-Item (Join-Path $Src 'images\dimm\*.png') (Join-Path $PluginDir 'images\dimm') -Force
Remove-Item $stage -Recurse -Force

$status = (Get-AuthenticodeSignature (Join-Path $PluginDir 'TridentZ5ForIcue.dll')).Status
Write-Host "Plugin signature: $status"
Write-Host ''
Write-Host 'Installed. Lighting writes are still OFF.'
Write-Host "1. Check detection:  & '$SvcDir\tz5svc.exe' --scan"
Write-Host "2. Read $DataDir\service.log and set EnableWrites=1 in service.ini only if the scan looks right."
Write-Host "3. Restart-Service $ServiceName, then start iCUE."
