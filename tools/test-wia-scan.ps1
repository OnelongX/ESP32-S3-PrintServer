# Windows WIA diagnostic for the USB/IP scanner passthrough.
#
# Lists WIA scanners, sets the common intent/resolution properties, then tries
# the standard WIA output formats in order. The scanned page is deleted unless
# -Keep is passed (the glass may contain the user's document).
#
# Before running, if the WIA Transfer keeps failing:
#   - Device Manager -> Imaging devices -> the Brother scanner -> Disable/Enable
#     (or reboot Windows), then re-attach USB/IP;
#   - keep the USB/IP port attached (`usbip attach -r <device> -b 1-1`);
#   - check the device serial log for `proxy ctl c0/03` and scanner OUT/IN
#     traffic while this script runs.
[CmdletBinding()]
param(
    [string]$OutDir = (Join-Path $env:TEMP 'oneprint-wia'),
    [switch]$Keep,
    [int]$Dpi = 200
)
$ErrorActionPreference = 'Stop'
Start-Transcript -Path (Join-Path $env:TEMP 'oneprint-wia-test.log') -Append | Out-Null
$dm = New-Object -ComObject WIA.DeviceManager
$all = @($dm.DeviceInfos)
if (-not $all.Count) { throw 'no WIA devices found' }
foreach ($d in $all) {
    try { Write-Host ("WIA type={0} name={1}" -f $d.Type, $d.Properties.Item('Name').Value) }
    catch { Write-Host ("WIA type={0} (name unavailable)" -f $d.Type) }
}
$info = $all | Where-Object { $_.Type -eq 1 } | Select-Object -First 1
if (-not $info) { throw 'no WIA scanner (Type=1)' }

$dev = $info.Connect()
$item = $dev.Items.Item(1)
Write-Host ("scanner items: {0}" -f $dev.Items.Count)

# WIA_IPS_CUR_INTENT (1=color), XRES/YRES. Some vendor WIA minidrivers refuse
# Transfer until the intent is explicit.
foreach ($pair in @(@(6146, 1), @(6147, $Dpi), @(6148, $Dpi))) {
    $id = $pair[0]; $value = $pair[1]
    try {
        $prop = $item.Properties.Item($id)
        $prop.Value = $value
        Write-Host ("set property {0} = {1}" -f $id, $value)
    } catch {
        Write-Host ("set property {0} failed: {1}" -f $id, $_.Exception.Message)
    }
}

$formats = [ordered]@{
    BMP     = '{B96B3CAB-0728-11D3-9D7B-0000F81EF32E}'
    JPEG    = '{B96B3CAE-0728-11D3-9D7B-0000F81EF32E}'
    PNG     = '{B96B3CAF-0728-11D3-9D7B-0000F81EF32E}'
    default = ''
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$ok = $false
foreach ($name in $formats.Keys) {
    $path = Join-Path $OutDir ("wia_{0}.bin" -f $name)
    Remove-Item $path -Force -ErrorAction SilentlyContinue
    try {
        $image = if ($formats[$name]) { $item.Transfer($formats[$name]) } else { $item.Transfer() }
        $image.SaveFile($path)
        $bytes = (Get-Item -LiteralPath $path).Length
        Write-Host ("OK format={0} bytes={1}" -f $name, $bytes)
        if (-not $Keep) { Remove-Item $path -Force }
        $ok = $true
        break
    } catch {
        Write-Host ("FAIL format={0} error={1}" -f $name, $_.Exception.Message)
    }
}
if (-not $ok) {
    throw 'WIA Transfer failed for every format; reset the WIA driver/device and check the device scanner log'
}
Write-Host 'WIA scan passed'
