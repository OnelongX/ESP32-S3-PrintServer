# Repair the Brother MFC-7470D WIA/STI registration for the USB/IP virtual
# scanner (Windows 10/11). The TWAIN DS (BrSc09d) uses the WIA/STI stack, but a
# device installed by the generic usbscan class can miss the Brother INF's
# BrWia20USB.AddReg values and the StillImage\Devices key, so TWAIN reports
# TW006/TW011 even though the USB status poll works.
#
# What this script does (elevated):
#   1. finds the Imaging device USB\VID_04F9&PID_0271&MI_01\...
#   2. writes the missing per-device values from oem46.inf:
#        HardwareConfig=4, USDClass={FA4665BD-...}, DeviceData\OpenTimeout
#   3. restarts the device so the STI class installer creates StillImage\Devices
#   4. if the key is still absent, creates the STI device entry manually
#   5. restarts stisvc, tries WiaRpc, and lists WIA devices
#
# It does not uninstall drivers and does not touch the printer device. Run it
# from an elevated PowerShell (the script self-elevates when needed).
[CmdletBinding()]
param(
    [string]$InstanceId = '',
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$WiaClsid = '{FA4665BD-ADC8-428f-A50B-E18425BA23AD}'
$WiaDll = 'BrWi209d.dll'
$UiClassId = '{4DB1AD10-3391-11D2-9A33-00C04FA36145}'
$StiRoot = 'HKLM:\SYSTEM\CurrentControlSet\Control\StillImage\Devices'

$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $DryRun -and -not $isAdmin) {
    Write-Host 'Requesting administrator rights...'
    Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-NoExit', '-File', "`"$PSCommandPath`""
    ) | Out-Null
    exit
}

if (-not $DryRun) {
    try { Start-Transcript -Path (Join-Path $env:TEMP 'oneprint-wia-fix.log') -Append | Out-Null } catch {}
}

if (-not $InstanceId) {
    $dev = Get-PnpDevice -Class Image -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -like 'USB\VID_04F9&PID_0271&MI_01\*' } |
        Select-Object -First 1
    if (-not $dev) { throw 'Brother MFC-7470D Imaging device (MI_01) not found; attach USB/IP first' }
    $InstanceId = $dev.InstanceId
}
$dev = Get-PnpDevice -InstanceId $InstanceId -ErrorAction SilentlyContinue
if (-not $dev) { throw "device not found: $InstanceId" }
$name = $dev.FriendlyName
$devKey = "HKLM:\SYSTEM\CurrentControlSet\Enum\$InstanceId"
if (-not (Test-Path -LiteralPath $devKey)) { throw "device registry key not found: $devKey" }
$ddKey = Join-Path $devKey 'DeviceData'

Write-Host "Device: $InstanceId ($name)"
Write-Host ("Current: HardwareConfig={0} USDClass={1} STI={2}" -f `
    (Get-ItemProperty -LiteralPath $devKey -Name HardwareConfig -ErrorAction SilentlyContinue).HardwareConfig, `
    (Get-ItemProperty -LiteralPath $devKey -Name USDClass -ErrorAction SilentlyContinue).USDClass, `
    (Test-Path $StiRoot))
Write-Host ("WIA DLL: {0} exists={1}, CLSID={2} exists={3}" -f $WiaDll,
    (Test-Path (Join-Path $env:windir "System32\$WiaDll")), $WiaClsid,
    (Test-Path "HKLM:\SOFTWARE\Classes\CLSID\$WiaClsid"))
if (-not (Test-Path (Join-Path $env:windir "System32\$WiaDll"))) {
    throw "$WiaDll missing; reinstall the Brother scanner driver first"
}
if ($DryRun) {
    Write-Host 'Dry run only; no registry or device changes were made.'
    exit 0
}

# 1. Values from oem46.inf [BrWia20USB.AddReg]
New-ItemProperty -LiteralPath $devKey -Name HardwareConfig -PropertyType DWord -Value 4 -Force | Out-Null
New-ItemProperty -LiteralPath $devKey -Name USDClass -PropertyType String -Value $WiaClsid -Force | Out-Null
New-ItemProperty -LiteralPath $devKey -Name 'UI Class ID' -PropertyType String -Value $UiClassId -Force | Out-Null
if (-not (Test-Path -LiteralPath $ddKey)) { New-Item -Path $ddKey -Force | Out-Null }
New-ItemProperty -LiteralPath $ddKey -Name OpenTimeout -PropertyType DWord -Value 360000 -Force | Out-Null
Write-Host 'Wrote HardwareConfig / USDClass / DeviceData\OpenTimeout.'

# 2. Restart the device so the STI class installer runs.
Write-Host 'Restarting the Imaging device...'
& pnputil.exe /restart-device "$InstanceId" | Out-Host
Start-Sleep -Seconds 5
if (-not (Test-Path $StiRoot)) {
    Write-Host 'StillImage\Devices still absent; disabling/enabling the device...'
    Disable-PnpDevice -InstanceId $InstanceId -Confirm:$false -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 2
    Enable-PnpDevice -InstanceId $InstanceId -Confirm:$false -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 5
}

# 3. Fallback: create the STI device entry from the INF DeviceData values.
if (-not (Test-Path $StiRoot)) {
    Write-Host 'Creating the STI device entry manually (fallback).'
    New-Item -Path $StiRoot -Force | Out-Null
    $key = Join-Path $StiRoot ("{" + [guid]::NewGuid().ToString().ToUpper() + "}")
    New-Item -Path $key -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name DeviceName -PropertyType String -Value $name -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name DeviceType -PropertyType DWord -Value 1 -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name DeviceSubType -PropertyType DWord -Value 1 -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name Capabilities -PropertyType DWord -Value 0x39 -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name Port -PropertyType String -Value 'USB' -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name Driver -PropertyType String -Value $WiaDll -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name 'UI DLL' -PropertyType String -Value $WiaDll -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name Server -PropertyType String -Value 'local' -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name TwainDS -PropertyType String -Value 'BrSc09d' -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name Model -PropertyType String -Value '0-GENERAL' -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name STIFILE -PropertyType String -Value 'sti.dll' -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name 'UI Class ID' -PropertyType String -Value $UiClassId -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name HardwareConfig -PropertyType DWord -Value 4 -Force | Out-Null
    New-ItemProperty -LiteralPath $key -Name USDClass -PropertyType String -Value $WiaClsid -Force | Out-Null
    New-Item -Path (Join-Path $key 'DeviceData') -Force | Out-Null
    New-ItemProperty -LiteralPath (Join-Path $key 'DeviceData') -Name OpenTimeout -PropertyType DWord -Value 360000 -Force | Out-Null
}

# 4. Restart the WIA service and (best effort) WiaRpc.
Restart-Service stisvc -Force -ErrorAction SilentlyContinue
Start-Service WiaRpc -ErrorAction SilentlyContinue
Start-Sleep -Seconds 3

Write-Host ('STI Devices key exists = {0}' -f (Test-Path $StiRoot))
Write-Host ('Device HardwareConfig = {0}, USDClass = {1}' -f `
    (Get-ItemProperty -LiteralPath $devKey -Name HardwareConfig -ErrorAction SilentlyContinue).HardwareConfig, `
    (Get-ItemProperty -LiteralPath $devKey -Name USDClass -ErrorAction SilentlyContinue).USDClass)
try {
    $dm = New-Object -ComObject WIA.DeviceManager
    Write-Host ('WIA devices: {0}' -f $dm.DeviceInfos.Count)
    foreach ($d in $dm.DeviceInfos) {
        if ($d.Type -eq 1) {
            $item = $d.Connect().Items.Item(1)
            Write-Host ('WIA scanner: {0}; item properties: {1}' -f $d.Properties.Item('Name').Value, $item.Properties.Count)
        }
    }
} catch {
    Write-Host "WIA enumeration failed: $($_.Exception.Message)"
}
Write-Host 'Done. Reopen NAPS2, select TWAIN TW-Brother MFC-7470D, and scan.'
