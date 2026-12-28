#Requires -Version 5.1
<#
.SYNOPSIS
    Attach a OnePrint USB/IP virtual printer and bind a Windows printer queue to
    the USBPRINT port Windows creates for it.

.DESCRIPTION
    The OnePrint firmware exposes the attached USB printer as a standard USB
    Printer Class device over USB/IP. usbip-win2 (UDE) enumerates it, usbprint.sys
    reads the IEEE 1284 device ID and the vendor printer INF installs the driver
    and a queue automatically. This script handles the remaining cases:

      * attach the remote device (no hard-coded USB001/USB002/USB003 port),
      * find the USBPRINT node that is actually connected right now,
      * reuse or create the queue on that port,
      * clear a stale "work offline" flag left by an earlier detach,
      * optionally print the Windows test page and detach afterwards.

    Queue creation and clearing work offline require an elevated PowerShell.
    Attach/detect/test-page work unelevated.

.PARAMETER Device
    OnePrint IPv4 address or host name, e.g. 192.168.3.151.

.PARAMETER BusId
    USB/IP bus id shown in the OnePrint USB/IP panel. Default 1-1.

.PARAMETER QueueName
    Queue to create/use when the PnP-created queue is missing. Default
    "OnePrint USB/IP".

.PARAMETER DriverName
    Installed Windows driver name. Default: the driver Windows selected for the
    detected USBPRINT node (its DeviceDesc), else the Microsoft PCL6 class
    driver for PCL6 printers.

.PARAMETER TestPage
    Print the Windows test page after the queue is online.

.PARAMETER Detach
    Detach the USB/IP device after the optional test page.

.PARAMETER Recreate
    Remove an existing queue with QueueName first (elevated).

.PARAMETER Clean
    Remove queues named "USBIP *" on USBPRINT ports and exit; combine with
    -WhatIf to list them without changing anything.

.PARAMETER WhatIf
    With -Clean, print the queues that would be removed.

.EXAMPLE
    .\install-oneprint-usbip.ps1 -Device 192.168.3.151 -TestPage

.EXAMPLE
    .\install-oneprint-usbip.ps1 -Clean -WhatIf
#>
[CmdletBinding()]
param(
    [string]$Device,
    [string]$BusId = '1-1',
    [string]$Usbip,
    [string]$QueueName = 'OnePrint USB/IP',
    [string]$DriverName,
    [switch]$TestPage,
    [switch]$Detach,
    [switch]$Recreate,
    [switch]$Clean,
    [switch]$WhatIf,
    [switch]$FixDiscovery,
    [int]$WaitSeconds = 30
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    return ([Security.Principal.WindowsPrincipal]$id).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
}

# Allow the OnePrint tray to receive the AirUSB mDNS replies (UDP 5353).
# One-time, elevation required; the discovery itself is optional because the
# tray always falls back to the configured device IP.
function Enable-AirUsbFirewall {
    $name = 'OnePrint AirUSB mDNS'
    if (Get-NetFirewallRule -DisplayName $name -ErrorAction SilentlyContinue) {
        Write-Output "firewall rule already present: $name"
        return
    }
    if (-not (Test-Admin)) { throw 'Administrator rights are required for -FixDiscovery.' }
    $rule = @{
        DisplayName = $name
        Direction   = 'Inbound'
        Protocol    = 'UDP'
        LocalPort   = 5353
        Action      = 'Allow'
        Profile     = 'Domain,Private'
    }
    $tray = Join-Path $PSScriptRoot 'OnePrintTray.exe'
    if (Test-Path -LiteralPath $tray) { $rule['Program'] = $tray }
    New-NetFirewallRule @rule | Out-Null
    Write-Output "firewall rule added: $name ($($rule['Program']))"
}

if ($FixDiscovery) {
    Enable-AirUsbFirewall
    exit 0
}

function Find-Usbip {
    if ($Usbip) {
        if (-not (Test-Path -LiteralPath $Usbip)) { throw "usbip.exe not found: $Usbip" }
        return $Usbip
    }
    $candidates = @(
        (Join-Path $env:ProgramFiles 'USBip\usbip.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'USBip\usbip.exe')
    )
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath $c)) { return $c }
    }
    $cmd = Get-Command usbip.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw 'usbip.exe not found. Install usbip-win2 first.'
}

function Get-UsbipPorts([string]$Exe) {
    # Port NN: ... -> usbip://HOST:PORT/BUS
    $ports = @()
    $current = $null
    foreach ($line in (& $Exe port 2>$null)) {
        if ($line -match '^\s*Port\s+(\d+):') {
            if ($current) { $ports += $current }
            $current = [pscustomobject]@{ Port = [int]$Matches[1]; Uri = $null }
        } elseif ($current -and $line -match 'usbip://([^/]+)/(\S+)') {
            $current.Uri = "usbip://$($Matches[1])/$($Matches[2])"
        }
    }
    if ($current) { $ports += $current }
    return $ports
}

function Get-ConnectedUsbIds {
    $ids = New-Object System.Collections.Generic.HashSet[string]
    foreach ($line in (& pnputil.exe /enum-devices /connected 2>$null)) {
        if ($line -match '(USB\\VID_[0-9A-Fa-f]{4}&PID_[0-9A-Fa-f]{4}\\[^\s]+)') {
            [void]$ids.Add($Matches[1].ToUpperInvariant())
        }
    }
    return $ids
}

function Get-UsbPrintNodes {
    $root = 'HKLM:\SYSTEM\CurrentControlSet\Enum\USBPRINT'
    if (-not (Test-Path $root)) { return @() }
    $nodes = @()
    foreach ($vendor in Get-ChildItem $root -ErrorAction SilentlyContinue) {
        foreach ($instance in Get-ChildItem $vendor.PSPath -ErrorAction SilentlyContinue) {
            $props = Get-ItemProperty $instance.PSPath -ErrorAction SilentlyContinue
            if (-not $props) { continue }
            $hw = @($props.HardwareID) | Select-Object -First 1
            $params = Get-ItemProperty (Join-Path $instance.PSPath 'Device Parameters') -ErrorAction SilentlyContinue
            $nodes += [pscustomobject]@{
                InstanceId = $instance.PSChildName
                HardwareId = [string]$hw
                DeviceDesc = [string]$props.DeviceDesc
                PortName   = [string]$params.PortName
                KeyPath    = $instance.PSPath
            }
        }
    }
    return $nodes
}

function Get-PortDeviceId([string]$Port) {
    $path = "HKLM:\SYSTEM\CurrentControlSet\Control\Print\Monitors\USB Monitor\Ports\$Port"
    $p = Get-ItemProperty $path -ErrorAction SilentlyContinue
    if ($p) { return [string]$p.'Device Id' }
    return ''
}

function Get-Queues {
    $root = 'HKLM:\SYSTEM\CurrentControlSet\Control\Print\Printers'
    $queues = @()
    foreach ($q in Get-ChildItem $root -ErrorAction SilentlyContinue) {
        $p = Get-ItemProperty $q.PSPath -ErrorAction SilentlyContinue
        if ($p) {
            $queues += [pscustomobject]@{
                Name       = $q.PSChildName
                Port       = [string]$p.Port
                DriverName = [string]$p.'Printer Driver'
                Attributes = [int]$p.Attributes
            }
        }
    }
    return $queues
}

function Clear-WorkOffline([string]$Name) {
    $escaped = $Name.Replace("'", "''")
    try {
        $p = Get-CimInstance -ClassName Win32_Printer -Filter "Name='$escaped'" -ErrorAction Stop
    } catch {
        Write-Warning "Cannot query Win32_Printer: $($_.Exception.Message)"
        return
    }
    if (-not $p) { return }
    if ($p.WorkOffline) {
        try {
            Set-CimInstance -InputObject $p -Property @{ WorkOffline = $false } -ErrorAction Stop
            Write-Host "Cleared work offline on '$Name'."
        } catch {
            Write-Warning "Could not clear work offline on '$Name' (run elevated): $($_.Exception.Message)"
        }
    }
}

# --- clean ----------------------------------------------------------------
if ($Clean) {
    $stale = @(Get-Queues | Where-Object {
        $_.Name -match '^USBIP(\s|$)' -and $_.Port -match '^USB\d+$'
    })
    if (-not $stale) { Write-Host 'No stale USBIP queues found.'; return }
    foreach ($q in $stale) {
        if ($WhatIf) { Write-Host "Would remove queue '$($q.Name)' on $($q.Port)"; continue }
        if (-not (Test-Admin)) { throw 'Cleaning queues requires an elevated PowerShell.' }
        Remove-Printer -Name $q.Name -ErrorAction Stop
        Write-Host "Removed queue '$($q.Name)' on $($q.Port)"
    }
    return
}
if (-not $Device) { throw 'Specify -Device, or use -Clean.' }

function Test-UsbipUriHost([string]$Uri, [string]$TargetHost) {
    if (-not $Uri -or -not $TargetHost) { return $false }
    $clean = $TargetHost.Trim().Trim('[', ']')
    if (-not $clean) { return $false }
    $escaped = [regex]::Escape($clean)
    return $Uri -match "^usbip://(?:\[$escaped\]|$escaped)(?:[:/]|`$)"
}

function Test-PrinterDriverInstalled([string]$Name) {
    if (-not $Name) { return $false }
    if (Get-Command Get-PrinterDriver -ErrorAction SilentlyContinue) {
        if (Get-PrinterDriver -Name $Name -ErrorAction SilentlyContinue) { return $true }
    }
    $envs = 'HKLM:\SYSTEM\CurrentControlSet\Control\Print\Environments'
    foreach ($ver in @('Version-3', 'Version-4')) {
        foreach ($arch in @('Windows x64', 'Windows ARM64', 'Windows NT x86')) {
            $key = Join-Path $envs "$arch\Drivers\$ver\$Name"
            if (Test-Path -LiteralPath $key) { return $true }
        }
    }
    return $false
}

# --- attach ---------------------------------------------------------------
$exe = Find-Usbip
$ports = Get-UsbipPorts $exe
$remote = $ports | Where-Object { Test-UsbipUriHost $_.Uri $Device } | Select-Object -First 1
if (-not $remote) {
    Write-Host "Attaching ${Device}:${BusId} ..."
    $out = & $exe attach -r $Device -b $BusId --once -t 2>&1
    if ($LASTEXITCODE -ne 0) { throw "usbip attach failed: $out" }
    Start-Sleep -Seconds 2
    $ports = Get-UsbipPorts $exe
}

# --- find the connected USBPRINT node ------------------------------------
$deadline = (Get-Date).AddSeconds($WaitSeconds)
$node = $null
while ((Get-Date) -lt $deadline -and -not $node) {
    $connected = Get-ConnectedUsbIds
    $candidates = @(Get-UsbPrintNodes | Where-Object {
        $_.HardwareId -and $_.HardwareId -notmatch 'UnknownPrinter' -and $_.PortName
    })
    $node = $candidates | Where-Object {
        $id = Get-PortDeviceId $_.PortName
        $id -and $connected.Contains($id.ToUpperInvariant())
    } | Sort-Object { [int]($_.PortName -replace '\D', '') } -Descending | Select-Object -First 1
    if (-not $node) { Start-Sleep -Milliseconds 750 }
}

if (-not $node) {
    $nodes = @(Get-UsbPrintNodes | Where-Object { $_.PortName })
    $detail = ($nodes | ForEach-Object { "  $($_.PortName): $($_.HardwareId) [$($_.DeviceDesc)]" }) -join "`n"
    throw "No connected USBPRINT node found. Attached ports:`n$detail"
}

$port = $node.PortName
$hwid = $node.HardwareId
Write-Host "USBPRINT node: $hwid"
Write-Host "Port: $port (device $(Get-PortDeviceId $port))"

# --- queue ----------------------------------------------------------------
$queues = @(Get-Queues)
$queue = $queues | Where-Object { $_.Port -eq $port } | Select-Object -First 1

if ($Recreate -and $queue) {
    if (-not (Test-Admin)) { throw 'Recreate requires an elevated PowerShell.' }
    Remove-Printer -Name $queue.Name -ErrorAction Stop
    $queue = $null
}

if (-not $queue) {
    if (-not (Test-Admin)) {
        throw "No queue on $port. Run this script from an elevated PowerShell so it can create '$QueueName'."
    }
    if ($queues | Where-Object { $_.Name -eq $QueueName }) {
        Remove-Printer -Name $QueueName -ErrorAction Stop
    }
    $driver = $DriverName
    if (-not $driver) {
        # DeviceDesc is the model name the vendor INF installed (v3 or v4).
        $driver = ($node.DeviceDesc -replace '^@[^;]*;', '') -replace ';$', ''
        if (-not (Test-PrinterDriverInstalled $driver)) {
            Write-Host "Installing the inbox Microsoft PCL6 class driver ..."
            Add-PrinterDriver -Name 'Microsoft PCL6 Class Driver' -InfPath (Join-Path $env:windir 'INF\prnms005.inf') -ErrorAction Stop
            $driver = 'Microsoft PCL6 Class Driver'
        }
    }
    Write-Host "Creating queue '$QueueName' with driver '$driver' on $port ..."
    Add-Printer -Name $QueueName -DriverName $driver -PortName $port -ErrorAction Stop
    $queue = Get-Queues | Where-Object { $_.Port -eq $port } | Select-Object -First 1
    if (-not $queue) { throw "Queue creation did not produce a queue on $port." }
}

Write-Host "Queue: $($queue.Name) ($($queue.DriverName)) on $($queue.Port)"
Clear-WorkOffline $queue.Name

if ($TestPage) {
    Write-Host "Printing Windows test page to '$($queue.Name)' ..."
    & rundll32.exe printui.dll,PrintUIEntry /k /n $queue.Name
}

if ($Detach) {
    $ports = Get-UsbipPorts $exe
    $mine = $ports | Where-Object { Test-UsbipUriHost $_.Uri $Device } | Select-Object -First 1
    if ($mine) {
        & $exe detach -p $mine.Port
    }
}
