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

if ($errors.Count -gt 0) {
    Write-Host 'RELEASE CHECK FAILED'
    $errors | ForEach-Object { Write-Host "  - $_" }
    exit 1
}
Write-Host "RELEASE CHECK PASSED for $Version"
exit 0
