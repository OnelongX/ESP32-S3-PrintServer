# Black-box Windows acceptance collector for OnePrint USB/IP.
# Collects what the offline harness cannot prove: Windows sees the device,
# the vendor driver binds, a queue exists, WIA enumerates, and what the last
# crash state was. It never attaches USB/IP itself.
param(
    [string]$PrinterName = '',
    [switch]$Print,
    [string]$OutFile = (Join-Path $env:TEMP 'oneprint-windows-acceptance.json')
)

$ErrorActionPreference = 'Continue'
$report = [ordered]@{
    generated = (Get-Date).ToString('o')
    host      = $env:COMPUTERNAME
    os        = (Get-CimInstance Win32_OperatingSystem).Caption
    usbip     = @()
    pnp       = @()
    printers  = @()
    spooler   = $null
    wia       = @()
    wiaTransfer = $null
    printTest = $null
    bugchecks = @()
    notes     = @()
}

$usbip = 'C:\Program Files\USBip\usbip.exe'
if (Test-Path -LiteralPath $usbip) {
    $report.usbip = @(& $usbip port 2>&1 | ForEach-Object { "$_" })
} else {
    $report.notes += 'usbip.exe not found'
}

$report.pnp = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
    Where-Object { $_.InstanceId -match 'VID_04F9|VID_04A9|USBPRINT' } |
    Select-Object Status, Class, FriendlyName, InstanceId, Problem)

$report.printers = @(Get-Printer -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match 'Canon|Brother|OnePrint' } |
    Select-Object Name, DriverName, PortName, PrinterStatus)

$report.spooler = Get-Service Spooler -ErrorAction SilentlyContinue | Select-Object Status, StartType

try {
    $dm = New-Object -ComObject WIA.DeviceManager
    $devices = @()
    for ($i = 1; $i -le $dm.DeviceInfos.Count; $i++) {
        $info = $dm.DeviceInfos.Item($i)
        $devices += [ordered]@{
            id   = "$($info.DeviceID)"
            type = $info.Type
            name = "$($info.Properties['Name'].Value)"
        }
    }
    $report.wia = $devices
} catch {
    $report.notes += "WIA enumeration failed: $($_.Exception.Message)"
}

# A real WIA transfer is the only proof the vendor minidriver works.
try {
    $dm = New-Object -ComObject WIA.DeviceManager
    if ($dm.DeviceInfos.Count -ge 1) {
        $dev = $dm.DeviceInfos.Item(1).Connect()
        if ($dev.Items.Count -ge 1) {
            $item = $dev.Items.Item(1)
            $sw = [Diagnostics.Stopwatch]::StartNew()
            $img = $item.Transfer()
            $sw.Stop()
            $data = $img.FileData
            $report.wiaTransfer = [ordered]@{
                ok      = $true
                format  = "$($img.FormatID)"
                width   = $img.Width
                height  = $img.Height
                bytes   = if ($null -ne $data) { $data.Length } else { 0 }
                ms      = $sw.ElapsedMilliseconds
                props   = $item.Properties.Count
            }
        }
    }
} catch {
    $report.wiaTransfer = [ordered]@{ ok = $false; error = "$($_.Exception.Message)" }
}

if ($Print) {
    $target = if ($PrinterName) { $PrinterName } else { ($report.printers | Select-Object -First 1).Name }
    if ($target) {
        try {
            "OnePrint acceptance $(Get-Date -Format s)" | Out-Printer -Name $target -ErrorAction Stop
            Start-Sleep -Seconds 5
            $jobs = @(Get-PrintJob -PrinterName $target -ErrorAction SilentlyContinue |
                Select-Object Id, DocumentName, JobStatus, SubmittedTime)
            $report.printTest = [ordered]@{ printer = $target; submitted = $true; jobs = $jobs }
        } catch {
            $report.printTest = [ordered]@{ printer = $target; submitted = $false; error = "$($_.Exception.Message)" }
        }
    } else {
        $report.notes += 'no matching printer queue for -Print'
    }
}

$report.bugchecks = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 1001 } -MaxEvents 5 -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'bugcheck' } |
    ForEach-Object { [ordered]@{ at = $_.TimeCreated.ToString('o'); message = ($_.Message -split "`n")[0] } })

$report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $OutFile -Encoding UTF8
Write-Host "wrote $OutFile"
