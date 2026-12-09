# Issue a one-use workbench grant. Run on the trusted release-signing PC only.
# Never deploy this signer or its key to the public control service.
param([Parameter(Mandatory)][string]$Request, [Parameter(Mandatory)][switch]$Approve)
$ErrorActionPreference = 'Stop'
if (!$Approve -or $Request.Trim() -cnotmatch '\AOPCLD001:(1|3|5|7|9|11|13|15):([0-9a-f]{64})\z') {
    throw 'Expected a reviewed OPCLD001:<1|3|5|7|9|11|13|15>:<64 lowercase hex> workbench request and -Approve'
}
[byte]$flags = [byte]::Parse($Matches[1])
$nonce = $Matches[2]
[byte[]]$message = [Text.Encoding]::ASCII.GetBytes('OPCLD001') + (0..31 | ForEach-Object {
    [Convert]::ToByte($nonce.Substring($_ * 2, 2), 16)
}) + $flags
$key = [Security.Cryptography.CngKey]::Open('Esp32PrintBridge.OTA.P256.v1')
try {
    $blob = $key.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)
    if ($blob.Length -ne 72) { throw 'Unexpected public key format' }
    $pub = '0x04,' + (($blob[8..71] | ForEach-Object { '0x{0:x2}' -f $_ }) -join ',')
    $anchor = Join-Path $PSScriptRoot '../src/ota_public_key.inc'
    if ([IO.File]::ReadAllText($anchor).Trim() -cne $pub) { throw 'Key does not match the device release anchor' }
    $sha = [Security.Cryptography.SHA256]::Create()
    $ec = [Security.Cryptography.ECDsaCng]::new($key)
    $sig = $ec.SignHash($sha.ComputeHash($message))
    if ($sig.Length -ne 64) { throw 'Unexpected ECDSA signature length' }
    ($sig | ForEach-Object { '{0:x2}' -f $_ }) -join ''
} finally {
    if ($ec) { $ec.Dispose() }
    if ($sha) { $sha.Dispose() }
    $key.Dispose()
}
