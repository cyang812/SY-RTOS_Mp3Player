[CmdletBinding()]
param(
    [string]$Name = 'dev_ecdsa_p256.pem',
    [switch]$Force
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$py = Join-Path $root 'tests\.build\sbsfu-python\Scripts\python.exe'
$prep = Join-Path $root 'third_party\sbsfu\upstream\Middlewares\ST\STM32_Secure_Engine\Utilities\KeysAndImages\prepareimage.py'
if (!(Test-Path -LiteralPath $py -PathType Leaf)) {
    throw "SBSFU Python venv not found at $py. Create it and install tools\sbsfu\requirements.txt first."
}
if (!(Test-Path -LiteralPath $prep -PathType Leaf)) {
    throw "Official prepareimage.py not found at $prep. Run tools\sbsfu\import-package.ps1 first."
}
$keyDir = Join-Path $root '.local\sbsfu-keys'
[IO.Directory]::CreateDirectory($keyDir) | Out-Null
$keyPath = Join-Path $keyDir $Name
if ((Test-Path -LiteralPath $keyPath) -and !$Force) {
    throw "KEY_EXISTS: Refusing to overwrite existing key $keyPath without -Force."
}
& $py $prep keygen -k $keyPath -t ecdsa-p256
if ($LASTEXITCODE -ne 0) {
    throw "Official prepareimage.py keygen failed with exit code $LASTEXITCODE."
}
$verify = Join-Path $PSScriptRoot 'verify-image.py'
$fp = & $py $verify pubkey-fingerprint --key $keyPath
if ($LASTEXITCODE -ne 0) {
    throw 'Failed to compute non-secret public key fingerprint.'
}
"DEV KEY GENERATED (TEMPORARY DEVELOPMENT FIXTURE ONLY - NEVER COMMIT OR USE AS PRODUCTION TRUST ANCHOR)"
"Private key path (git-ignored): $keyPath"
"Public key SHA-256 fingerprint: $fp"
