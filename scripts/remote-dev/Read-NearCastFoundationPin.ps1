$ErrorActionPreference = 'Stop'
$pinPath = Join-Path $PSScriptRoot 'axfoundation.lock.json'
if (!(Test-Path -LiteralPath $pinPath -PathType Leaf)) {
    throw 'This NearCast checkout does not contain a reviewed axfoundation Windows tools pin.'
}
$pin = Get-Content -LiteralPath $pinPath -Raw -Encoding UTF8 | ConvertFrom-Json
if ($pin.repository -cne 'Mostorm-Labs/axfoundation' -or $pin.commit -cnotmatch '^[a-f0-9]{40}$' -or
    $pin.version -cnotmatch '^\d+\.\d+\.\d+$' -or $pin.archiveSha256 -cnotmatch '^[a-f0-9]{64}$' -or
    $pin.manifestSha256 -cnotmatch '^[a-f0-9]{64}$') {
    throw 'The axfoundation lock must identify a reviewed commit and a Windows tools version.'
}
$pin
