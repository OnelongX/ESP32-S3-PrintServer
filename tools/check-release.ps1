Param(
    [string]$Version
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$errors = @()

if (-not $Version) {
    $cmake = Join-Path $root 'CMakeLists.txt'
    $m = Select-String -Path $cmake -Pattern 'set\(PROJECT_VER "([^"]+)"\)'
    if (-not $m) { Write-Host 'FAIL  PROJECT_VER not found'; exit 1 }
    $Version = $m.Matches[0].Groups[1].Value
}
$cmake = Join-Path $root 'CMakeLists.txt'
$m = Select-String -Path $cmake -Pattern 'set\(PROJECT_VER "([^"]+)"\)'
if (-not $m -or $m.Matches[0].Groups[1].Value -ne $Version) {
    $errors += "CMakeLists PROJECT_VER does not match $Version"
}

$rel = Join-Path $root "release-$Version"
if (-not (Test-Path -LiteralPath $rel)) { $errors += "release folder missing: $rel" }

$expected = @(
    "firmware/OnePrint-$Version-full.bin",
    "firmware/OnePrint-$Version.app.bin",
    "ota/OnePrint-$Version.espota"
)
foreach ($f in $expected) {
    if (-not (Test-Path -LiteralPath (Join-Path $rel $f))) { $errors += "missing $f" }
}

$sums = Join-Path $rel 'SHA256SUMS.txt'
if (Test-Path -LiteralPath $sums) {
    foreach ($line in Get-Content -LiteralPath $sums -Encoding UTF8) {
        if ($line -notmatch '^([0-9a-fA-F]{64})\s+(.+)$') { continue }
        $hash = $Matches[1].ToLower()
        $name = $Matches[2].Trim()
        $file = Join-Path $rel ($name.Replace('/', '\'))
        if (-not (Test-Path -LiteralPath $file)) { $errors += "SHA256SUMS file missing: $name"; continue }
        $actual = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLower()
        if ($actual -ne $hash) { $errors += "hash mismatch: $name" }
    }
} else {
    $errors += "SHA256SUMS.txt missing"
}

$full = Join-Path $rel "firmware/OnePrint-$Version-full.bin"
if (Test-Path -LiteralPath $full) {
    $len = (Get-Item -LiteralPath $full).Length
    if ($len -ne 16777216) { $errors += "full image is $len bytes, expected 16777216" }
}

$app = Join-Path $rel "firmware/OnePrint-$Version.app.bin"
$py = Join-Path $root '..\idf-tools\python_env\idf6.1_py3.13_env\Scripts\python.exe'
if ((Test-Path -LiteralPath $app) -and (Test-Path -LiteralPath $py)) {
    $info = & $py -m esptool --chip esp32s3 image-info $app 2>&1 | Out-String
    if ($LASTEXITCODE -eq 0) {
        if ($info -notmatch "App version:\s*$([regex]::Escape($Version))") {
            $errors += "app image version does not match $Version"
        }
    } else {
        $errors += 'esptool image-info failed'
    }
} else {
    $errors += 'app image or esptool python missing'
}

$spdir = Join-Path (Split-Path -Parent $root) "OnePrint-$Version-service-pack"
if (Test-Path -LiteralPath $spdir) {
    $pkg = Get-ChildItem -LiteralPath $spdir -Directory | Where-Object { $_.Name -like '03-*' } | Select-Object -First 1
    if ($pkg) {
        foreach ($f in @("firmware/OnePrint-$Version.app.bin", "ota/OnePrint-$Version.espota")) {
            if (-not (Test-Path -LiteralPath (Join-Path $pkg.FullName ($f.Replace('/', '\'))))) { $errors += "service pack missing $f" }
        }
    } else {
        $errors += 'service pack 03 folder missing'
    }
} else {
    $errors += "service pack folder missing: $spdir"
}

if ($errors.Count -gt 0) {
    Write-Host 'RELEASE CHECK FAILED'
    $errors | ForEach-Object { Write-Host "  - $_" }
    exit 1
}
Write-Host "RELEASE CHECK PASSED for $Version"
exit 0
