# Build the OnePrint USB/IP Windows GUI EXE with the system csc.exe.
# The installer script is embedded, so the EXE is self-contained (usbip-win2
# and the vendor printer driver are still required on the target machine).
param([string]$OutDir = (Join-Path $PSScriptRoot 'dist'))
$ErrorActionPreference = 'Stop'
$csc = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $csc)) { $csc = 'C:\Windows\Microsoft.NET\Framework\v4.0.30319\csc.exe' }
if (-not (Test-Path -LiteralPath $csc)) { throw 'csc.exe (Windows .NET Framework) not found.' }
$src = Join-Path $PSScriptRoot 'OnePrintUsbip.cs'
$ps1 = Join-Path $PSScriptRoot 'install-oneprint-usbip.ps1'
if (-not (Test-Path -LiteralPath $src) -or -not (Test-Path -LiteralPath $ps1)) {
    throw 'OnePrintUsbip.cs or install-oneprint-usbip.ps1 is missing.'
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$exe = Join-Path $OutDir 'OnePrintUsbip.exe'
& $csc /nologo /target:winexe /optimize+ "/out:$exe" `
    "/resource:$ps1,install-oneprint-usbip.ps1" `
    /reference:System.Windows.Forms.dll /reference:System.Drawing.dll $src
if ($LASTEXITCODE -ne 0) { throw "csc failed ($LASTEXITCODE)" }
Write-Output $exe
