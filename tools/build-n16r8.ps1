# Build with ESP-IDF already exported, or use the existing workspace toolchain.
[CmdletBinding()]
param([switch]$Qemu, [switch]$Brother, [switch]$Brother7470D, [switch]$Provisioning, [switch]$UsbIp,
      [string]$Version)
if (($Brother -or $Brother7470D -or $Provisioning) -and -not $Qemu) { throw 'Test profiles require -Qemu.' }
if (($Brother -and ($Brother7470D -or $Provisioning)) -or ($Brother7470D -and $Provisioning)) { throw 'Choose only one QEMU test profile.' }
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
        # Override PROJECT_VER for this build only, then restore the file. This
        # avoids editing the shared CMakeLists.txt for every version bump.
        $cmakeOriginal = [IO.File]::ReadAllText($cmake)
        $updated = [regex]::Replace($cmakeOriginal, '(?m)^set\(PROJECT_VER\s+"[^"]*"\)',
                                    "set(PROJECT_VER `"$Version`")")
        if ($updated -eq $cmakeOriginal) { throw "PROJECT_VER not found in $cmake" }
        [IO.File]::WriteAllText($cmake, $updated, [Text.UTF8Encoding]::new($false))
    }
    python tools/gen_local_config.py
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    python tools/gen_web.py
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    $build = if ($UsbIp) { 'build-usbip' } elseif ($Provisioning) { 'build-qemu-provisioning' } elseif ($Brother7470D) { 'build-qemu-brother-7470d' } elseif ($Brother) { 'build-qemu-brother' } elseif ($Qemu) { 'build-qemu' } else { 'build' }
    # Preserve the array when only one argument is added.
    [string[]]$extra = @()
    if ($Qemu) { $extra += @('-DPRINTSERVER_QEMU_SELFTEST=ON', '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.qemu') }
    if ($UsbIp) { $extra += '-DPRINTSERVER_USBIP=ON' } else { $extra += '-DPRINTSERVER_USBIP=OFF' }
    if ($Provisioning) { $extra += '-DPRINTSERVER_QEMU_PROVISIONING=ON' }
    if ($Brother7470D) { $extra += '-DPRINTSERVER_QEMU_BROTHER_7470D=ON' }
    if ($Brother) { $extra += '-DPRINTSERVER_QEMU_BROTHER=ON' }
    python (Join-Path $env:IDF_PATH 'tools/idf.py') -B $build -DIDF_TARGET=esp32s3 -DCOMPONENTS=src "-DSDKCONFIG=$project/$build/sdkconfig" @extra build
    exit $LASTEXITCODE
} finally {
    if ($null -ne $cmakeOriginal) { [IO.File]::WriteAllText($cmake, $cmakeOriginal, [Text.UTF8Encoding]::new($false)) }
    Pop-Location
}
