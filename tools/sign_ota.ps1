# Sign an ESPPrint hardware image using a non-exportable Windows current-user CNG key.
param([switch]$Initialize, [string]$Image, [string]$Out)
$ErrorActionPreference = 'Stop'
$name = 'Esp32PrintBridge.OTA.P256.v1'
$pubFile = Join-Path $PSScriptRoot '../src/ota_public_key.inc'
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
    $isN16r8 = $data.Length -ge 4096 -and $data.Length -le 4MB -and $data.Length -ge 305 -and
        $data[12] -eq 9 -and $data[13] -eq 0 -and
        [Text.Encoding]::ASCII.GetString($data,288,17) -ceq "ESPPRINT/N16R8/1`0"
    $isWroom32 = $data.Length -ge 4096 -and $data.Length -le 0x1F0000 -and $data.Length -ge 307 -and
        $data[12] -eq 0 -and $data[13] -eq 0 -and
        [Text.Encoding]::ASCII.GetString($data,288,19) -ceq "ESPPRINT/WROOM32/1`0"
    if ($data[0] -ne 233 -or (-not $isN16r8 -and -not $isWroom32)) {throw 'Expected real hardware application image (ESPPRINT/N16R8/1 or ESPPRINT/WROOM32/1)'}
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