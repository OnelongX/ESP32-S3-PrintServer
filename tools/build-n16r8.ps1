# Build with ESP-IDF already exported, or use the existing workspace toolchain.
[CmdletBinding()]
param([switch]$Qemu, [switch]$Brother, [switch]$Brother7470D, [switch]$Provisioning, [switch]$CloudTest,
      [switch]$UsbIp, [switch]$UsbIpImport, [string]$UsbIpImportHost, [string]$Version, [string]$OtaHost, [string]$EmbedHp1020Fw, [switch]$PthreadDiag, [switch]$HeapDiag)
if (($Brother -or $Brother7470D -or $Provisioning -or $CloudTest) -and -not $Qemu) { throw 'Test profiles require -Qemu.' }
$profiles = @($Brother, $Brother7470D, $Provisioning, $CloudTest) | Where-Object { $_ }
if ($profiles.Count -gt 1) { throw 'Choose only one QEMU test profile.' }
if ($UsbIp -and $Qemu) { throw 'USB/IP mode requires a real ESP32-S3.' }
if ($Version -match '["\\]') { throw 'Version must not contain quotes or backslashes.' }
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
if (-not $env:IDF_PATH) {
    $localEnv = Join-Path (Split-Path -Parent $project) 'source-build-env.ps1'
    if (-not (Test-Path -LiteralPath $localEnv)) { throw 'Activate an ESP-IDF environment first.' }
    . $localEnv
}
Push-Location -LiteralPath $project
$cmake = Join-Path $project 'CMakeLists.txt'
$cmakeOriginal = $null
try {
    if ($Version) {
        # Override PROJECT_VER for this build only, then restore the exact
        # bytes (including a possible UTF-8 BOM) in `finally`.
        $cmakeOriginal = [IO.File]::ReadAllBytes($cmake)
        $bom = $cmakeOriginal.Length -ge 3 -and $cmakeOriginal[0] -eq 0xEF -and
               $cmakeOriginal[1] -eq 0xBB -and $cmakeOriginal[2] -eq 0xBF
        $offset = if ($bom) { 3 } else { 0 }
        $text = [Text.Encoding]::UTF8.GetString($cmakeOriginal, $offset, $cmakeOriginal.Length - $offset)
        $updated = [regex]::Replace($text, '(?m)^set\(PROJECT_VER\s+"[^"]*"\)',
                                    "set(PROJECT_VER `"$Version`")")
        if ($updated -eq $text) { throw "PROJECT_VER not found in $cmake" }
        $bytes = [Text.Encoding]::UTF8.GetBytes($updated)
        if ($bom) { $bytes = [byte[]](0xEF, 0xBB, 0xBF) + $bytes }
        [IO.File]::WriteAllBytes($cmake, $bytes)
    }
    python tools/gen_local_config.py
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    python tools/gen_web.py
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    $build = if ($UsbIp) { 'build-usbip' } elseif ($CloudTest) { 'build-qemu-cloud' } elseif ($Provisioning) { 'build-qemu-provisioning' } elseif ($Brother7470D) { 'build-qemu-brother-7470d' } elseif ($Brother) { 'build-qemu-brother' } elseif ($Qemu) { 'build-qemu' } else { 'build' }
    # Preserve the array when only one argument is added.
    [string[]]$extra = @()
    if ($Qemu) { $extra += @('-DPRINTSERVER_QEMU_SELFTEST=ON', '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.qemu') }
    if ($UsbIp) { $extra += '-DPRINTSERVER_USBIP=ON' } else { $extra += '-DPRINTSERVER_USBIP=OFF' }
    # A previous dev import must never persist into the next hardware build.
    if ($UsbIpImport) { $extra += '-DPRINTSERVER_USBIP_IMPORT=ON' }
    else { $extra += '-DPRINTSERVER_USBIP_IMPORT=OFF' }
    if ($UsbIpImportHost) { $extra += "-DUSBIP_IMPORT_HOST=$UsbIpImportHost" }
    if ($OtaHost) { $extra += "-DOTA_HOST=$OtaHost" }
    if ($EmbedHp1020Fw) {
        # CMake cache paths use forward slashes; the blob itself never enters the source tree.
        $extra += "-DPRINTSERVER_EMBED_HP1020_FW=$($EmbedHp1020Fw -replace '\\','/')"
    } else {
        # Always pass the option: a cache entry left by an earlier embedded build
        # must not silently keep a vendor blob linked into a later image.
        $extra += '-DPRINTSERVER_EMBED_HP1020_FW='
    }
    # Always pass the option: a cached ON from an earlier diagnostic build must
    # not silently keep the --wrap wrapper linked into a later image.
    if ($PthreadDiag) { $extra += '-DPRINTSERVER_PTHREAD_DIAG=ON' }
    else { $extra += '-DPRINTSERVER_PTHREAD_DIAG=OFF' }
    if ($HeapDiag) { $extra += '-DPRINTSERVER_HEAP_DIAG=ON' }
    else { $extra += '-DPRINTSERVER_HEAP_DIAG=OFF' }
    if ($Provisioning) { $extra += '-DPRINTSERVER_QEMU_PROVISIONING=ON' }
    if ($CloudTest) { $extra += @('-DPRINTSERVER_QEMU_PROVISIONING=ON', '-DPRINTSERVER_QEMU_CLOUD_TEST=ON') }
    if ($Brother7470D) { $extra += '-DPRINTSERVER_QEMU_BROTHER_7470D=ON' }
    if ($Brother) { $extra += '-DPRINTSERVER_QEMU_BROTHER=ON' }
    python (Join-Path $env:IDF_PATH 'tools/idf.py') -B $build -DIDF_TARGET=esp32s3 -DCOMPONENTS=src "-DSDKCONFIG=$project/$build/sdkconfig" @extra build
    exit $LASTEXITCODE
} finally {
    if ($null -ne $cmakeOriginal) { [IO.File]::WriteAllBytes($cmake, $cmakeOriginal) }
    Pop-Location
}
