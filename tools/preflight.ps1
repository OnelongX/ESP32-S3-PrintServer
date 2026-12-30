# OnePrint preflight: run before every commit and every flash.
#
# It checks the resource budgets that caused the 0.3.144-0.3.151 failures,
# runs the host USB/IP tests, builds both firmware variants, builds the tray
# app, signs and verifies both profiles in isolated directories. The QEMU self test runs
# when a qemu-system-xtensa binary and a usable bash (PlatformIO and make
# inside that shell) are available; otherwise the Windows boot smoke runs,
# rebuilt from the current sources.
#
# Usage:  pwsh tools/preflight.ps1
#         pwsh tools/preflight.ps1 -SkipHost -SkipTray
#
# Exit code 0 only when every enabled step passes.
[CmdletBinding()]
param(
    [switch]$SkipHost,
    [switch]$SkipBuild,
    [switch]$SkipTray,
    [switch]$SkipSign,
    [switch]$SkipWeb,
    [switch]$E2e,
    [switch]$HostFull,
    [switch]$QemuFull,
    [switch]$SkipQemu
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$ps = (Get-Command powershell.exe -CommandType Application -ErrorAction Stop).Source
$script:failed = 0
$script:skipped = 0
$results = [System.Collections.Generic.List[string]]::new()

function Pass([string]$name) {
    $script:results.Add("PASS  $name")
    Write-Host "PASS  $name" -ForegroundColor Green
}
function Fail([string]$name, [string]$detail) {
    $script:failed++
    $script:results.Add("FAIL  $name -- $detail")
    Write-Host "FAIL  $name -- $detail" -ForegroundColor Red
}
function Skip([string]$name, [string]$why) {
    $script:skipped++
    $script:results.Add("SKIP  $name -- $why")
    Write-Host "SKIP  $name -- $why" -ForegroundColor Yellow
}
function Run([string]$name, [scriptblock]$body) {
    Write-Host "`n== $name" -ForegroundColor Cyan
    try {
        & $body
        Pass $name
    } catch {
        Fail $name $_.Exception.Message
    }
}

# A `bash` on PATH is not enough: on Windows it is often the WSL launcher, which
# fails when no distribution is installed, and the shell suites also need their
# tools inside that shell. Probe before choosing a shell path, otherwise the gate
# fails for environment reasons instead of reporting the code.
function Get-UsableBash([string]$Probe) {
    $b = (Get-Command bash -ErrorAction SilentlyContinue).Source
    if (-not $b) { return $null }
    try {
        & $b -c $Probe *> $null
        if ($LASTEXITCODE -eq 0) { return $b }
    } catch {
    }
    return $null
}

function Read-Utf8([string]$path) {
    if (-not (Test-Path $path)) { throw "missing $path" }
    return [IO.File]::ReadAllText($path)
}

function Bin-Version([string]$bin) {
    if (-not (Test-Path $bin)) { throw "missing $bin" }
    $bytes = [IO.File]::ReadAllBytes($bin)
    return [Text.Encoding]::ASCII.GetString($bytes, 48, 32).Trim([char]0)
}

function Find-IdfPython {
    $candidates = @(@(
        $env:IDF_PYTHON,
        (Join-Path $root '..\idf-tools\python_env\idf6.1_py3.13_env\Scripts\python.exe'),
        (Get-Command python -ErrorAction SilentlyContinue).Source
    ) | Where-Object { $_ -and (Test-Path $_) })
    if (-not $candidates) { throw 'IDF python not found; set IDF_PYTHON' }
    return $candidates[0]
}

Write-Host "OnePrint preflight at $root" -ForegroundColor Cyan
Write-Host "git: $(& git -C $root rev-parse --short HEAD 2>$null) $(& git -C $root status --porcelain | Measure-Object -Line | Select-Object -ExpandProperty Lines) dirty files"

# ---------------------------------------------------------------------------
# Check the index, including forced additions that bypass .gitignore.
if ((& git -C $root rev-parse --is-inside-work-tree 2>$null) -eq 'true') {
    Run 'private source boundary' {
        $tracked = @(& git -C $root ls-files -- server/ OnePrint-Private/ web/tests/control.mjs web/tests/admin-e2e.mjs)
        if ($LASTEXITCODE -ne 0 -or $tracked.Count) { throw 'Keep server code and console tests in the private workspace' }
    }
} else { Skip 'private source boundary' 'no Git index in exported source' }

# Static resource budgets. These mirror the compile-time assertions, but give
# a readable failure before spending a minute in the compiler.
# ---------------------------------------------------------------------------
$hardware = Join-Path $PSScriptRoot 'n16r8_harness.py'
Run 'N16R8 defaults and worker policies' {
    & (Find-IdfPython) $hardware
    if ($LASTEXITCODE) { throw 'N16R8 source checks failed' }
}
Run 'static resource budgets' {
    $usb = Read-Utf8 (Join-Path $root 'src/usb_printer.c')
    $scan = Read-Utf8 (Join-Path $root 'components/scanner/scan_service.c')
    $events = Read-Utf8 (Join-Path $root 'components/airprint/events.c')
    $air = Read-Utf8 (Join-Path $root 'components/airprint/airprint.c')
    # A clean clone has no generated sdkconfig yet; check the defaults then, and
    # always check them for the switches that make a fresh build usable.
    $sdkPath = Join-Path $root 'build/sdkconfig'
    if (-not (Test-Path -LiteralPath $sdkPath)) {
        $sdkPath = Join-Path $root 'sdkconfig'
        if (-not (Test-Path -LiteralPath $sdkPath)) { $sdkPath = Join-Path $root 'sdkconfig.defaults' }
    }
    $sdk = Read-Utf8 $sdkPath
    $sdkDefaults = Read-Utf8 (Join-Path $root 'sdkconfig.defaults')

    $outSize = [int]([regex]::Match($usb, 'OUT_XFER_SIZE\s+(\d+)').Groups[1].Value)
    $outCount = [int]([regex]::Match($usb, 'OUT_XFER_COUNT\s+(\d+)').Groups[1].Value)
    if (!$outSize -or !$outCount -or $outSize * $outCount -gt 8 * 1024) {
        throw "USB OUT DMA buffers: $outSize x $outCount > 8 KB"
    }

    $scanStack = [int]([regex]::Match($scan, 'THREAD_STACK\s+\((\d+)\s*\*\s*1024\)').Groups[1].Value) * 1024
    if ($scanStack -lt 20 * 1024) {
        throw "scan THREAD_STACK $scanStack < 20 KB (kept scan overflows)"
    }

    $hubStack = [int]([regex]::Match($events, 'HUB_STACK\s+\((\d+)\s*\*\s*1024\)').Groups[1].Value) * 1024
    if (!$hubStack -or $hubStack -gt 12 * 1024) {
        throw "events HUB_STACK $hubStack > 12 KB (does not fit the internal block)"
    }

    # The cloud worker runs mbedTLS and NVS writes, so its stack is internal and
    # cannot be moved to PSRAM. It needs headroom and it must not starve the heap.
    $cloud = Read-Utf8 (Join-Path $root 'src/cloud_control.c')
    $cloudStack = [int]([regex]::Match($cloud, '#define\s+CLOUD_WORKER_STACK\s+\((\d+)\s*\*\s*1024\)').Groups[1].Value) * 1024
    if ($cloudStack -lt 16 * 1024) {
        throw "cloud CLOUD_WORKER_STACK $cloudStack < 16 KB (mbedTLS + NVS left 1196 B of 12288)"
    }
    if ($cloudStack -gt 20 * 1024) {
        throw "cloud CLOUD_WORKER_STACK $cloudStack > 20 KB (an internal stack this large starves the heap)"
    }
    $pfw = Read-Utf8 (Join-Path $root 'src/printer_fw_store.c')
    $pfwStack = [int]([regex]::Match($pfw, '#define\s+PFW_SUPERVISOR_STACK\s+\((\d+)\s*\*\s*1024\)').Groups[1].Value) * 1024
    if ($pfwStack -lt 16 * 1024 -or $pfwStack -gt 20 * 1024) {
        throw "printer_fw PFW_SUPERVISOR_STACK $pfwStack outside 16..20 KB (runs mbedTLS + flash writes)"
    }
    $connStack = [int]([regex]::Match($air, 'CONN_STACK_SIZE\s+\((\d+)\s*\*\s*1024\)').Groups[1].Value) * 1024
    if ($connStack -lt 16 * 1024) {
        throw "CONN_STACK_SIZE $connStack < 16 KB"
    }
    # Scope the order check to network_task: wifi_start() also appears elsewhere.
    $mainSrc = Read-Utf8 (Join-Path $root 'src/main.c')
    $task = $mainSrc.IndexOf('static void network_task(')
    if ($task -lt 0) { throw 'network_task() not found in src/main.c' }
    # Ignore // comments: the explanation above the call names wifi_start() too.
    $code = (($mainSrc.Substring($task) -split "`n") | ForEach-Object { ($_ -replace '//.*$', '') }) -join "`n"
    $managed = $code.IndexOf('management_init(')
    $wifiStart = $code.IndexOf('wifi_start(')
    if ($managed -lt 0 -or $wifiStart -lt 0 -or $managed -gt $wifiStart) {
        throw 'management_init() must run before wifi_start() in network_task(): the setup portal needs admin state, CSRF and the saved names'
    }
    foreach ($src in @('src/main.c', 'src/wifi.c')) {
        foreach ($line in (Read-Utf8 (Join-Path $root $src) -split "`n")) {
            if ($line -match 'raw9100_start\(' -and $line -notmatch 'raw9100_configured' -and $line -notmatch '"dev"') {
                throw "$src calls raw9100_start() without honouring RAW9100=0"
            }
        }
    }

    if ($sdk -notmatch 'CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y') {
        throw 'CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY is not enabled'
    }
    if ($sdkDefaults -notmatch 'CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y') {
        throw 'CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY is missing from sdkconfig.defaults (PSRAM stacks would be dropped on a fresh build)'
    }
    $always = [int]([regex]::Match($sdk, 'CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=(\d+)').Groups[1].Value)
    if ($always -lt 8192) {
        throw "SPIRAM_MALLOC_ALWAYSINTERNAL=$always < 8192 (flash-touching tasks would get PSRAM stacks)"
    }
    if ($sdk -notmatch 'CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y') {
        throw 'mbedTLS allocations are internal: one cloud poll handshake can exhaust the internal heap and starve the flash-touching workers'
    }
    Write-Host "  OUT DMA $($outSize * $outCount) B, scan stack $scanStack B, hub $hubStack B, conn $connStack B, cloud $cloudStack B, pfw $pfwStack B, always-internal $always, sdkconfig $sdkPath"
}

# ---------------------------------------------------------------------------
# Host tests (USB/IP wire + proxy).
# ---------------------------------------------------------------------------
if (-not $SkipHost) {
    Run 'N16R8 negative cases and fragmented-heap scan' {
        & (Find-IdfPython) (Join-Path $PSScriptRoot 'test_n16r8_harness.py')
        if ($LASTEXITCODE) { throw 'N16R8 harness regression' }
    }
    Run 'host USB/IP tests' {
        & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run-usbip-tests.ps1')
        if ($LASTEXITCODE -ne 0) { throw "run-usbip-tests.ps1 exited $LASTEXITCODE" }
    }
    Run 'portable C and Python host suites' {
        & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run-portable-host-tests.ps1') -Python (Find-IdfPython)
        if ($LASTEXITCODE -ne 0) { throw "run-portable-host-tests.ps1 exited $LASTEXITCODE" }
    }
} else { Skip 'host USB/IP tests' 'skipped by flag' }

# ---------------------------------------------------------------------------
# Firmware builds (normal and USB/IP). The compile-time assertions in the
# source are checked by both builds.
# ---------------------------------------------------------------------------
$normalBin = Join-Path $root 'build/usb_host_probe.bin'
$usbipBin = Join-Path $root 'build-usbip/usb_host_probe.bin'
if (-not $SkipBuild) {
    Run 'firmware build (normal)' {
        & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-n16r8.ps1')
        if ($LASTEXITCODE -ne 0) { throw "normal build exited $LASTEXITCODE" }
        & (Find-IdfPython) $hardware --build (Split-Path $normalBin) --variant normal
        if ($LASTEXITCODE) { throw 'normal hardware profile failed' }
        $v = Bin-Version $normalBin
        Write-Host "  version $v"
    }
    Run 'firmware build (USB/IP)' {
        & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-n16r8.ps1') -UsbIp
        if ($LASTEXITCODE -ne 0) { throw "USB/IP build exited $LASTEXITCODE" }
        & (Find-IdfPython) $hardware --build (Split-Path $usbipBin) --variant usbip
        if ($LASTEXITCODE) { throw 'dedicated USB/IP hardware profile failed' }
        $v = Bin-Version $usbipBin
        Write-Host "  version $v"
    }
} else { Skip 'firmware builds' 'skipped by flag' }

if (-not $SkipTray) {
    Run 'Windows tray build' {
        & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'windows/build-tray.ps1')
        if ($LASTEXITCODE -ne 0) { throw "tray build exited $LASTEXITCODE" }
        if (-not (Test-Path (Join-Path $root 'windows/dist/OnePrintTray.exe'))) {
            throw 'windows/dist/OnePrintTray.exe missing'
        }
    }
} else { Skip 'Windows tray build' 'skipped by flag' }

if (-not $SkipWeb) {
    Run 'web unit tests' {
        Push-Location (Join-Path $root 'web')
        try {
            & npm.cmd run test
            if ($LASTEXITCODE -ne 0) { throw "web unit tests exited $LASTEXITCODE" }
        } finally { Pop-Location }
    }
} else { Skip 'web unit tests' 'skipped by flag' }

if (-not $SkipWeb) {
    Run 'web type check' {
        Push-Location (Join-Path $root 'web')
        try {
            & npm.cmd run check
            if ($LASTEXITCODE -ne 0) { throw "svelte-check exited $LASTEXITCODE" }
        } finally { Pop-Location }
    }
} else { Skip 'web type check' 'skipped by flag' }

if ($E2e) {
    Run 'web e2e (Playwright mocked suites)' {
        $browserExe = $env:BROWSER_EXE
        if (-not $browserExe) {
            foreach ($cand in @(
                'C:\Program Files\Google\Chrome\Application\chrome.exe',
                'C:\Program Files (x86)\Google\Chrome\Application\chrome.exe',
                'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe',
                'C:\Program Files\Microsoft\Edge\Application\msedge.exe'
            )) {
                if (Test-Path -LiteralPath $cand) { $browserExe = $cand; break }
            }
        }
        Push-Location (Join-Path $root 'web')
        try {
            & npm.cmd run build
            if ($LASTEXITCODE -ne 0) { throw "web build exited $LASTEXITCODE" }
            $prevBrowser = $env:BROWSER_EXE
            $prevPython = $env:PYTHON
            if ($browserExe) { $env:BROWSER_EXE = $browserExe }
            $env:PYTHON = (Find-IdfPython)
            try {
                foreach ($suite in @('tests/workbench.mjs', 'tests/wifi-picker.mjs', 'tests/ota-ui.mjs',
                                     'tests/site-tools.mjs', 'tests/cups-quality.mjs', 'tests/scan-recovery.mjs')) {
                    Write-Host "  == Playwright: $suite"
                    & node $suite
                    if ($LASTEXITCODE -ne 0) { throw "$suite exited $LASTEXITCODE" }
                }
                if ($env:BASE -or $env:SERVER_PID) {
                    & node tests/e2e.mjs
                    if ($LASTEXITCODE -ne 0) { throw "web e2e.mjs exited $LASTEXITCODE" }
                }
            } finally {
                if ($null -eq $prevBrowser) { Remove-Item Env:BROWSER_EXE -ErrorAction SilentlyContinue }
                else { $env:BROWSER_EXE = $prevBrowser }
                if ($null -eq $prevPython) { Remove-Item Env:PYTHON -ErrorAction SilentlyContinue }
                else { $env:PYTHON = $prevPython }
            }
        } finally { Pop-Location }
    }
    $privateRoot = if ($env:ONEPRINT_PRIVATE_ROOT) { $env:ONEPRINT_PRIVATE_ROOT } else { Join-Path (Split-Path $root -Parent) 'OnePrint-Private' }
    $adminTest = Join-Path $privateRoot 'web/tests/admin-e2e.mjs'
    if (Test-Path -LiteralPath $adminTest) {
        Run 'admin console e2e (headless Chromium)' {
            & node $adminTest
            if ($LASTEXITCODE -ne 0) { throw "admin console e2e exited $LASTEXITCODE" }
        }
    } else { Skip 'admin console e2e' 'private workspace unavailable' }
} else { Skip 'web e2e' 'opt-in (-E2e)' }

if ($HostFull) {
    Run 'host full tests' {
        $bash = Get-UsableBash 'command -v make >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1'
        if (-not $bash) { throw 'no usable bash for the host full suite (needs make and python3 inside that shell)' }
        & $bash (Join-Path $Root 'tools/run_tests.sh')
        if ($LASTEXITCODE -ne 0) { throw "run_tests.sh exited $LASTEXITCODE" }
    }
} else { Skip 'host full tests' 'opt-in (-HostFull)' }

if (-not $SkipSign -and !$script:failed) {
    # Never delete or replace an existing release (both images share a version).
    foreach ($variant in 'normal','usbip') {
        Run "OTA sign + verify ($variant)" {
            $bin = if ($variant -eq 'normal') { $normalBin } else { $usbipBin }
            $ver = Bin-Version $bin
            $python = Find-IdfPython
            $dir = Join-Path (Split-Path $bin) 'preflight'
            New-Item -ItemType Directory -Force -Path $dir | Out-Null
            $out = Join-Path $dir ("OnePrint-$variant-" + [guid]::NewGuid().ToString('N') + '.espota')
            try {
                & $python $hardware --build (Split-Path $bin) --variant $variant
                if ($LASTEXITCODE) { throw 'refusing to sign an invalid hardware profile' }
                & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'ota-release.ps1') -Image $bin -Out $out -Python $python
                if ($LASTEXITCODE -or !(Test-Path -LiteralPath $out)) { throw 'OTA sign failed' }
                & $python $hardware --build (Split-Path $bin) --variant $variant --package $out
                if ($LASTEXITCODE) { throw 'signed payload or profile mismatch' }
                Write-Host "  verified $variant $ver, temporary package only"
            } finally {
                if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Force }
            }
        }
    }
} else { Skip 'OTA sign + verify' 'disabled or earlier failure' }

# ---------------------------------------------------------------------------
# Optional QEMU self test (needs bash and a matching qemu-system-xtensa).
# ---------------------------------------------------------------------------
$qemu = $env:QEMU_XTENSA
if (-not $qemu) {
    $c = Get-Command qemu-system-xtensa -ErrorAction SilentlyContinue
    if ($c) { $qemu = $c.Source }
}
if (-not $qemu) {
    $local = Join-Path (Split-Path -Parent $root) 'qemu-win\qemu\bin\qemu-system-xtensa.exe'
    if (Test-Path -LiteralPath $local) { $qemu = $local }
}
# qemu_selftest.sh needs a shell that really works: on Windows `bash` is often the
# WSL launcher (fails without a distribution), and the script also needs PlatformIO
# and make inside that shell. Probe before choosing the shell path, otherwise the
# gate fails for environment reasons instead of reporting the code.
$selftestProbe = 'command -v pio >/dev/null 2>&1 && command -v make >/dev/null 2>&1'
if ($SkipQemu) {
    Skip 'QEMU self test' 'skipped by flag'
} elseif ($QemuFull) {
    Run 'QEMU full self test' {
        if (-not $qemu) { throw 'qemu-system-xtensa not found (QEMU_XTENSA or qemu-win)' }
        $bash = Get-UsableBash $selftestProbe
        if (-not $bash) { throw 'no usable bash for qemu_selftest.sh (needs PlatformIO and make inside that shell)' }
        $env:QEMU_XTENSA = $qemu
        & $bash (Join-Path $PSScriptRoot 'qemu_selftest.sh')
        if ($LASTEXITCODE -ne 0) { throw "qemu_selftest.sh exited $LASTEXITCODE" }
    }
} elseif ($qemu) {
    $bash = Get-UsableBash $selftestProbe
    if ($bash) {
        Run 'QEMU self test' {
            $env:QEMU_XTENSA = $qemu
            & $bash (Join-Path $PSScriptRoot 'qemu_selftest.sh')
            if ($LASTEXITCODE -ne 0) { throw "qemu_selftest.sh exited $LASTEXITCODE" }
        }
    } else {
        if (Get-Command bash -ErrorAction SilentlyContinue) {
            Write-Host '  bash found but unusable for qemu_selftest.sh (no PlatformIO/make in that shell); using the Windows QEMU boot smoke' -ForegroundColor Yellow
        }
        Run 'QEMU boot smoke' {
            # -Rebuild: the boot smoke must exercise the current sources, not a
            # stale build-qemu image left behind by an earlier run.
            & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'qemu-smoke.ps1') -Rebuild -CheckWeb -Qemu $qemu
            if ($LASTEXITCODE -ne 0) { throw "qemu-smoke.ps1 exited $LASTEXITCODE" }
        }
    }
    Run 'QEMU MFC-7470D DPI persistence, landscape IPP, state, scan and recovery' {
        & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-n16r8.ps1') -Qemu -Brother7470D
        if ($LASTEXITCODE) { throw 'QEMU 7470D build failed' }
        & (Find-IdfPython) (Join-Path $PSScriptRoot 'qemu_bridge_smoke.py') $qemu --build (Join-Path $root 'build-qemu-brother-7470d') --brother-scan
        if ($LASTEXITCODE) { throw 'QEMU 7470D scanner regression' }
    }
} else {
    Skip 'QEMU self test' 'qemu-system-xtensa not found (install the Espressif Windows build or run on Linux/macOS)'
}

# ---------------------------------------------------------------------------
Write-Host "`n================ summary ================" -ForegroundColor Cyan
$results | ForEach-Object { Write-Host $_ }
Write-Host ("$($results.Count - $script:failed - $script:skipped) passed, $script:failed failed, $script:skipped skipped")
if ($script:failed -gt 0) {
    Write-Host 'PREFLIGHT FAILED' -ForegroundColor Red
    exit 1
}
Write-Host 'PREFLIGHT PASSED -- still verify the specific hardware path before claiming acceptance.' -ForegroundColor Green
exit 0
