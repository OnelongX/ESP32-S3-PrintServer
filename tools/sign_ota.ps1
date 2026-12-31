# Sign an ESPPrint hardware image using either the legacy Windows CNG key (K1)
# or the portable exportable PEM key (~/.oneprint/ota.pem, K2).
param([switch]$Initialize, [string]$Image, [string]$Out, [string]$Pem = '')
$ErrorActionPreference = 'Stop'
$name = 'Esp32PrintBridge.OTA.P256.v1'
$pubFile = Join-Path $PSScriptRoot '../src/ota_public_key.inc'

if (-not $Initialize -and ($Pem -or -not [Security.Cryptography.CngKey]::Exists($name))) {
    if (-not $Image) { throw 'Specify -Image' }
    if (-not $Pem) { $Pem = Join-Path $env:USERPROFILE '.oneprint\ota.pem' }
    if (-not (Test-Path -LiteralPath $Pem)) {
        throw "Neither CNG key '$name' nor exportable PEM key '$Pem' is available."
    }
    $py = @($env:IDF_PYTHON, $env:PYTHON, (Join-Path $env:LOCALAPPDATA 'Python\pythoncore-3.12-64\python.exe'), (Get-Command python -ErrorAction SilentlyContinue).Source) |
        Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if (-not $py) { throw 'python not found; set IDF_PYTHON or PYTHON' }
    $signArgs = @((Join-Path $PSScriptRoot 'sign_ota.py'), '--image', $Image, '--key', $Pem)
    if ($Out) { $signArgs += @('--out', $Out) }
    & $py @signArgs
    if ($LASTEXITCODE -ne 0) { throw "sign_ota.py failed ($LASTEXITCODE)" }
    return
}

if (-not [Security.Cryptography.CngKey]::Exists($name)) {
    if (-not $Initialize -or (Test-Path -LiteralPath $pubFile)) { throw 'Signing key unavailable. Do not overwrite an existing board trust anchor.' }
    $opts = [Security.Cryptography.CngKeyCreationParameters]::new()
    $opts.ExportPolicy = [Security.Cryptography.CngExportPolicies]::None
    $key = [Security.Cryptography.CngKey]::Create([Security.Cryptography.CngAlgorithm]::ECDsaP256,$name,$opts)
} else { $key = [Security.Cryptography.CngKey]::Open($name) }
try {
    $blob = $key.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)
    if ($blob.Length -ne 72) { throw 'Unexpected public key format' }
    $pub = '0x04,' + (($blob[8..71] | ForEach-Object { '0x{0:x2}' -f $_ }) -join ',')
    if ($Initialize -and -not (Test-Path -LiteralPath $pubFile)) { [IO.File]::WriteAllText($pubFile,$pub+[Environment]::NewLine) }
    if ([IO.File]::ReadAllText($pubFile).Trim() -cne $pub) { throw 'Public key does not match firmware trust anchor' }
    if (!$Image) { if ($Initialize) { return }; throw 'Specify -Image' }
    $data = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Image).Path)
    if ($data.Length -lt 4096 -or $data.Length -gt 4MB -or $data[0] -ne 233 -or [Text.Encoding]::ASCII.GetString($data,288,16) -cne "ESPPRINT/N16R8/1") {throw 'Expected real hardware application image'}
    $sha = [Security.Cryptography.SHA256]::Create()
    $digest = $sha.ComputeHash($data,0,$data.Length-32)
    if ([Convert]::ToBase64String($digest) -cne [Convert]::ToBase64String($data,$data.Length-32,32)) {throw 'Invalid ESP image checksum'}
    [byte[]]$header = [Text.Encoding]::ASCII.GetBytes('ESPSIGN1') + $data[48..79] + [BitConverter]::GetBytes([int]$data.Length) + $digest
    if ($header.Length -ne 76 -or [Text.Encoding]::ASCII.GetString($header,0,8) -cne 'ESPSIGN1') {
        throw "Internal error: malformed ESPSIGN1 header ($($header.Length) bytes)"
    }
    $ec = [Security.Cryptography.ECDsaCng]::new($key)
    $sig = $ec.SignHash($sha.ComputeHash($header))
    if ($sig.Length -ne 64) {throw 'Unexpected ECDSA signature length'}
    if (!$Out) {$Out = [IO.Path]::ChangeExtension((Resolve-Path -LiteralPath $Image).Path,'espota')}
    $stream = [IO.File]::Open($Out,[IO.FileMode]::CreateNew)
    try {foreach ($part in @($header,$sig,$data)) {$stream.Write($part,0,$part.Length)}} finally {$stream.Dispose()}
    Write-Output "Signed: $Out"
} finally {if ($ec) {$ec.Dispose()}; if ($sha) {$sha.Dispose()}; $key.Dispose()}