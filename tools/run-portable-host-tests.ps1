# Build and run the portable C and Python host regression suites on Windows
# (zero POSIX socket / OpenSSL dependencies, isolated temp build dir).
param(
    [string]$CC = 'gcc',
    [string]$Python = 'python'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$hostDir = Join-Path $root 'host'
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('oneprint-host-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

$inc = @(
    "-I$root\components\canon_bjl\include",
    "-I$root\components\airprint\include",
    "-I$root\components\airprint",
    "-I$root\components\scanner\include",
    "-I$root\components\scanner",
    "-I$root\components\webui\include",
    "-I$root\components\oled\include"
)
$common = @('-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-format', '-ffp-contract=off')

$bjl = @(
    "$root\components\canon_bjl\canon_bjl.c",
    "$root\components\canon_bjl\testpage.c",
    "$root\components\canon_bjl\bjl_render.c"
)
$printers = @(Get-ChildItem -Path "$root\components\printers\*.c" | ForEach-Object { $_.FullName }) + @("$hostDir\usb_ipp_transport_host.c")
$jpegEnc = "$root\components\scanner\jpeg_enc.c"
$pdfBase = @(
    "$root\components\pdf\objects.c",
    "$root\components\pdf\doc.c",
    "$root\components\pdf\filters.c",
    "$root\components\pdf\inflate.c"
)
$pdfRender = $pdfBase + @(
    "$root\components\pdf\jpeg.c",
    "$root\components\pdf\stb_image_impl.c",
    "$root\components\pdf\render.c",
    "$root\components\pdf\rasterize.c",
    "$root\components\pdf\pwg.c",
    "$root\components\pdf\image.c",
    "$root\components\pdf\font.c"
)

$script:suiteIdx = 0
function Build-And-Run([string]$Name, [string[]]$ArgsList, [string[]]$RunArgs = @(), [string]$WorkDir = $tmp) {
    $script:suiteIdx++
    # Avoid Windows UAC Installer Detection triggered by filenames containing "setup"/"update".
    $exe = Join-Path $tmp ("suite_$($script:suiteIdx).exe")
    & $CC @common @ArgsList '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw "$Name build failed (exit $LASTEXITCODE)" }
    Push-Location -LiteralPath $WorkDir
    try {
        & $exe @RunArgs | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "$Name test failed (exit $LASTEXITCODE)" }
    } finally {
        Pop-Location
    }
    Write-Host "  OK  $Name"
    return $exe
}

try {
    # 1. Core utilities, framing, LED, Wi-Fi setup, FW format/manifest, USB share, RAW 9100
    $null = Build-And-Run 'log_ring_host' @("-I$root\components\logring\include", "$hostDir\log_ring_host.c", "$root\components\logring\log_ring.c")
    $null = Build-And-Run 'catalog_host' ($inc + @("-I$root\components\printers", "$hostDir\catalog_host.c", "$root\components\printers\catalog.c"))
    $null = Build-And-Run 'ipp_out_host' @('-Dgmtime_r(tp,tmp)=gmtime_s((tmp),(tp))', "-I$root\components\airprint\include", "$hostDir\ipp_out_host.c", "$root\components\airprint\ipp.c")
    $null = Build-And-Run 'wifi_setup_host' @("-I$root\src", "$hostDir\wifi_setup_host.c", "$root\src\wifi_setup_form.c")
    $null = Build-And-Run 'cloud_scan_cache_host' @("$hostDir\cloud_scan_cache_host.c")
    $null = Build-And-Run 'status_led_host' @("-I$root\src", "$hostDir\status_led_host.c")
    $null = Build-And-Run 'printer_fw_manifest_host' @("$hostDir\printer_fw_manifest_host.c", "$root\src\printer_fw_manifest.c", "$root\src\printer_fw_policy.c")
    $null = Build-And-Run 'printer_fw_format_host' @("-I$hostDir", "$hostDir\printer_fw_format_host.c", "$root\src\printer_fw_format.c", "$root\src\printer_fw_policy.c")
    $null = Build-And-Run 'usb_share_host' @("-I$hostDir", "$hostDir\usb_share_host.c")
    $null = Build-And-Run 'raw9100_host' @("-I$root\src", "$hostDir\raw9100_host.c", "$root\src\raw9100_session.c")
    $null = Build-And-Run 'mfc7360_shared_host' @("-I$root\src", "$hostDir\mfc7360_shared_host.c", "$root\src\mfc7360_boundary.c", "$root\src\mfc7360_share.c")

    # 2. USB eSCL & IPP-over-USB streaming
    $null = Build-And-Run 'hp_usb_escl_host' ($inc + @("$hostDir\hp_usb_escl_host.c", "$root\components\scanner\hp_usb_escl.c"))
    $null = Build-And-Run 'hp_usb_ipp_host' ($inc + @(
        "$hostDir\hp_usb_ipp_host.c",
        "$root\components\printers\generic_ipp_pwg.c",
        "$root\components\printers\generic_ipp_usb.c",
        "$root\components\printers\generic_urf_ippusb.c",
        "$root\components\airprint\printer_driver.c",
        "$root\components\airprint\raster.c",
        '-lm'
    ))

    # 3. PDF filters, renderer, JPEG decoder, and DEFLATE round-trip
    $pdfInc = @("-I$root\components\pdf\include", "-I$root\components\pdf", "-I$root\components\airprint\include", "-I$root\components\airprint", "-I$root\components\scanner\include")
    $null = Build-And-Run 'pdf_filters_host' ($pdfInc + @("$hostDir\pdf_filters_host.c") + $pdfRender + @($jpegEnc, '-lm'))
    $null = Build-And-Run 'pdf_render_host' ($pdfInc + @("$hostDir\pdf_render_host.c") + $pdfRender + @("$root\components\airprint\raster.c", $jpegEnc, '-lm'))
    $null = Build-And-Run 'pdf_jpeg_host' ($pdfInc + @("$hostDir\pdf_jpeg_host.c") + $pdfRender + @($jpegEnc, '-lm'))
    Push-Location -LiteralPath $tmp
    try {
        & $Python "$root\tools\gen_pdf_inflate_vectors.py" | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'gen_pdf_inflate_vectors.py failed' }
    } finally { Pop-Location }
    $null = Build-And-Run 'pdf_inflate_host' @("-I$root\components\pdf\include", "-I$root\components\pdf", "$hostDir\pdf_inflate_host.c", "$root\components\pdf\inflate.c") @('inflate_comp.bin', 'inflate_raw.bin') $tmp

    # 4. OnePrint Remote v1 (OPR1 / HKDF / AEAD / Range / PCL5e / WSS)
    $null = Build-And-Run 'pb_remote_host' ($inc + @(
        "-I$root\components\oneprint_remote\include",
        "-I$root\components\oneprint_remote\src",
        "$hostDir\pb_remote_host.c",
        "$root\components\airprint\raster.c",
        "$root\components\airprint\printer_driver.c",
        "$root\components\printers\generic_pcl5e.c"
    ))

    # 5. Full driver registry, OPD1 driver packs, BJL/ZjStream/XQX/QPDL/Brother CRCs, and Canon CAPT
    $null = Build-And-Run 'drivers_host' ($inc + @("$hostDir\drivers_host.c") + $printers + @($jpegEnc) + $bjl + @("$root\components\airprint\printer_driver.c", "$root\components\airprint\raster.c", '-lm'))
    $drvPackExe = Build-And-Run 'driver_pack_host' ($inc + @("-I$root\components\printers", "$hostDir\driver_pack_host.c") + $printers + @($jpegEnc) + $bjl + @("$root\components\airprint\printer_driver.c", "$root\components\airprint\raster.c", '-lm'))
    $bjlExe = Build-And-Run 'bjl_host' ($inc + @("$hostDir\bjl_host.c") + $bjl + $printers + @($jpegEnc, "$root\components\airprint\printer_driver.c", '-lm')) @('selftest')
    $captObj = Join-Path $tmp 'capt_alloc.o'
    & $CC @common @inc '-DCAPT_POLL_SLEEP_US=0' '-Dmalloc=capt_test_malloc' '-Dcalloc=capt_test_calloc' '-Dfree=capt_test_free' '-c' "$root\components\printers\canon_capt.c" '-o' $captObj
    if ($LASTEXITCODE -ne 0) { throw 'capt_alloc.o build failed' }
    $printersNoCapt = @($printers | Where-Object { -not $_.EndsWith('\canon_capt.c') })
    $null = Build-And-Run 'capt_host' ($inc + @("$hostDir\capt_host.c", $captObj) + $bjl + $printersNoCapt + @($jpegEnc, "$root\components\airprint\printer_driver.c", '-lm'))

    # 6. Portable Python protocol & policy regression suites
    $pySuites = @(
        'test_usb_selector.py',
        'test_usb_print_admission.py',
        'test_usb_maintenance.py',
        'test_settings_pressure.py',
        'test_ota_status_pressure.py',
        'test_gdi_zjstream_harness.py',
        'test_gdi_zjstream_corrupt.py',
        'test_capt_evidence.py',
        'test_printer_catalog.py',
        'test_driver_pack.py',
        'test_ota_dual_anchor.py',
        'test_branding.py'
    )
    $prevBjlHost = $env:BJL_HOST
    $prevDrvPackHost = $env:DRIVER_PACK_HOST
    $env:BJL_HOST = $bjlExe
    $env:DRIVER_PACK_HOST = $drvPackExe
    Push-Location -LiteralPath $root
    try {
        foreach ($suite in $pySuites) {
            & $Python (Join-Path $PSScriptRoot $suite) | Out-Null
            if ($LASTEXITCODE -ne 0) { throw "$suite failed (exit $LASTEXITCODE)" }
            Write-Host "  OK  $suite"
        }
    } finally {
        Pop-Location
        if ($null -eq $prevBjlHost) { Remove-Item Env:BJL_HOST -ErrorAction SilentlyContinue }
        else { $env:BJL_HOST = $prevBjlHost }
        if ($null -eq $prevDrvPackHost) { Remove-Item Env:DRIVER_PACK_HOST -ErrorAction SilentlyContinue }
        else { $env:DRIVER_PACK_HOST = $prevDrvPackHost }
    }

    Write-Output "Portable host suites passed: 22 C + $($pySuites.Count) Python (no hardware)"
} finally {
    if (Test-Path -LiteralPath $tmp) {
        Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    }
}
