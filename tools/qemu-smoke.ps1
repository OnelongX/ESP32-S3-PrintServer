# Windows QEMU boot smoke for the emulated ESP32-S3 self-test firmware.
#
# The full tools/qemu_selftest.sh orchestration needs bash and PlatformIO; on
# Windows we build the ESP-IDF `-Qemu` firmware, merge/pad a 16 MB flash image,
# boot it under the Espressif QEMU Windows build and require the self-test to
# reach "QEMU_SELFTEST ipp ready" without dying first.
#
# QEMU: https://github.com/espressif/qemu/releases (esp-develop-9.2.2+,
# qemu-xtensa-softmmu-...-x86_64-w64-mingw32). Set QEMU_XTENSA or place it at
# ..\qemu-win\qemu\bin\qemu-system-xtensa.exe.
[CmdletBinding()]
param(
    [string]$Qemu = $env:QEMU_XTENSA,
    [switch]$SkipBuild,
    [switch]$Rebuild,
    [switch]$CheckWeb,
    [int]$TimeoutSec = 240
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

if (-not $Qemu) {
    $candidates = @(
        (Join-Path (Split-Path -Parent $root) 'qemu-win\qemu\bin\qemu-system-xtensa.exe'),
        (Get-Command qemu-system-xtensa -ErrorAction SilentlyContinue).Source
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
    if (-not $candidates) { throw 'qemu-system-xtensa not found; set QEMU_XTENSA or PATH' }
    $Qemu = [string](@($candidates)[0])
    $Qemu = (Resolve-Path -LiteralPath $Qemu).Path
}

$build = Join-Path $root 'build-qemu'
$app = Join-Path $build 'usb_host_probe.bin'
if (-not $SkipBuild -and ($Rebuild -or -not (Test-Path $app))) {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-n16r8.ps1') -Qemu
    if ($LASTEXITCODE) { throw "QEMU firmware build exited $LASTEXITCODE" }
}
if (-not (Test-Path $app)) { throw "missing $app; run tools/build-n16r8.ps1 -Qemu" }

$py = $env:IDF_PYTHON
if (-not $py) {
    $candidates = @(
        (Join-Path (Split-Path -Parent $root) 'idf-tools\python_env\idf6.1_py3.13_env\Scripts\python.exe'),
        (Get-Command python -ErrorAction SilentlyContinue).Source
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
    if (-not $candidates) { throw 'IDF python not found; set IDF_PYTHON' }
    $py = $candidates[0]
}

$merged = Join-Path $build 'merged.bin'
$flash = Join-Path $build 'flash.bin'
$serial = Join-Path $build 'qemu-serial.log'
$stderr = Join-Path $build 'qemu-stderr.log'
Remove-Item $merged, $flash, $serial, $stderr -Force -ErrorAction SilentlyContinue

& $py -m esptool --chip esp32s3 merge-bin -o $merged --flash-mode dio --flash-freq 80m --flash-size 16MB `
    0x0 (Join-Path $build 'bootloader\bootloader.bin') `
    0x8000 (Join-Path $build 'partition_table\partition-table.bin') `
    0xf000 (Join-Path $build 'ota_data_initial.bin') `
    0x20000 $app 2>&1 | Out-Null
if ($LASTEXITCODE) { throw 'esptool merge_bin failed' }

# QEMU's ESP32-S3 MTD drive only accepts 2/4/8/16 MB images. The merged image
# is smaller; pad it to the full 16 MB (unused bytes stay zero).
$size = 16MB
$src = [IO.File]::ReadAllBytes($merged)
if ($src.Length -gt $size) { throw 'merged image larger than 16 MB' }
$image = New-Object byte[] $size
[Array]::Copy($src, 0, $image, 0, $src.Length)
[IO.File]::WriteAllBytes($flash, $image)

# Only manage our own QEMU process. An unrelated guest may be running.
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start()
try { $webPort = $listener.LocalEndpoint.Port } finally { $listener.Stop() }
$drive = "file=$($flash -replace '\\','/'),if=mtd,format=raw"
$ser = "file:$($serial -replace '\\','/')"
$qemuArgs = @(
    '-nographic', '-machine', 'esp32s3', '-drive', $drive,
    '-nic', "user,model=open_eth,hostfwd=tcp:127.0.0.1:$webPort-:80",
    '-serial', $ser, '-monitor', 'none'
)
$qemuDir = [IO.Path]::GetDirectoryName($Qemu)
if (-not $qemuDir) { $qemuDir = (Get-Location).Path }
$proc = Start-Process -FilePath $Qemu -ArgumentList $qemuArgs -WorkingDirectory $qemuDir `
    -PassThru -WindowStyle Hidden -RedirectStandardError $stderr
try {
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    $ready = $false
    while ((Get-Date) -lt $deadline) {
        if ($proc.HasExited) {
            $tail = Get-Content $stderr -Tail 3 -ErrorAction SilentlyContinue
            throw "QEMU exited early (code $($proc.ExitCode)): $($tail -join ' ')"
        }
        if (Test-Path $serial) {
            $text = Get-Content $serial -Raw -ErrorAction SilentlyContinue
            if ($text -match 'QEMU_SELFTEST ipp ready') { $ready = $true; break }
        }
        Start-Sleep -Milliseconds 500
    }
    if (-not $ready) { throw "QEMU did not reach 'QEMU_SELFTEST ipp ready' within $TimeoutSec s" }
    if ($CheckWeb) {
        $response = Invoke-WebRequest "http://127.0.0.1:$webPort/api/state" -TimeoutSec 10 -UseBasicParsing
        if ($response.StatusCode -ne 200) { throw "QEMU web /api/state HTTP $($response.StatusCode)" }
        $state = $response.Content | ConvertFrom-Json
        if (!$state.printer -or !$state.scan) { throw 'QEMU /api/state missing printer or scan' }
    }
    Write-Host 'QEMU boot smoke passed (QEMU_SELFTEST ipp ready)'
} finally {
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
}
