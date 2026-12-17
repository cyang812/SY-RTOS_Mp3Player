[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'High')]
param(
    [Parameter(Mandatory = $true)][string]$BundleDir,
    [switch]$ConfirmProvision
)
$ErrorActionPreference = 'Stop'

if (!$ConfirmProvision) {
    throw 'SECURE_PROVISION_CONFIRMATION_REQUIRED: Initial SWD provisioning overwrites internal flash (0x08000000..0x080FFFFF) and writes the QSPI version-floor metadata (0x909FD000..0x909FFFFF). No board access was attempted. Pass -ConfirmProvision (add -WhatIf to preview).'
}

$manifestPath = Join-Path $BundleDir 'manifest.json'
if (!(Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    throw "SECURE_BUNDLE_INVALID: Missing manifest.json in $BundleDir"
}
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
$mergedFile = Join-Path $BundleDir $manifest.artifacts.swdProvisionBin.file
$floorFile  = Join-Path $BundleDir $manifest.artifacts.swdFloorRecordBin.file

function Get-Sha256Hex([string]$Path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($Path)
    try {
        return ([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-', '')
    } finally {
        $stream.Dispose()
        $sha.Dispose()
    }
}

foreach ($item in @(
    @{ Path = $mergedFile; Expected = $manifest.artifacts.swdProvisionBin.sha256 },
    @{ Path = $floorFile;  Expected = $manifest.artifacts.swdFloorRecordBin.sha256 }
)) {
    if (!(Test-Path -LiteralPath $item.Path -PathType Leaf)) {
        throw "SECURE_BUNDLE_INVALID: Missing artifact $($item.Path)"
    }
    $actual = Get-Sha256Hex $item.Path
    if ($actual -ne $item.Expected) {
        throw "SECURE_BUNDLE_HASH_MISMATCH: $($item.Path) SHA-256 differs from manifest.json"
    }
}

$programmer = 'C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe'
$loader = 'C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin\ExternalLoader\N25Q128A_STM32F746G-DISCO.stldr'

$actionSummary = "Provision SBSFU v$($manifest.version) (floor v$($manifest.initialFloor), pubkey $($manifest.publicKeySha256.Substring(0,16))...) to STM32F746G-Discovery internal flash 0x08000000 and QSPI metadata 0x909FE000 (preserving fonts 0x90000000..0x907FFFFF and settings 0x90FFE000..0x90FFFFFF; ZERO option-byte changes)"
if (!$PSCmdlet.ShouldProcess('STM32F746G-Discovery (SWD)', $actionSummary)) {
    return
}

foreach ($tool in @($programmer, $loader)) {
    if (!(Test-Path -LiteralPath $tool -PathType Leaf)) {
        throw "SECURE_PROVISION_TOOL_MISSING: $tool"
    }
}

# Read-only Option Byte preflight: require RDP=0xAA (L0) and IWDG_SW=1; NEVER modify option bytes!
$obText = (& $programmer -c port=SWD -ob displ) | Out-String
if ($LASTEXITCODE -ne 0) {
    throw "SWD option-byte inspection failed (exit $LASTEXITCODE)."
}
if ($obText -notmatch 'RDP\s*:\s*0xAA' -or $obText -notmatch 'IWDG_SW\s*:\s*0x1') {
    throw "SECURE_PROVISION_OB_PREFLIGHT_FAILED: Expected RDP=0xAA (L0) and IWDG_SW=0x1 before learning-profile provisioning. Aborted without writing flash or option bytes.`n$obText"
}

Write-Host '=== [1/2] Programming SBSFU + Signed Active App @ 0x08000000 (Verify) ===' -ForegroundColor Cyan
& $programmer -c port=SWD -w $mergedFile 0x08000000 -v
if ($LASTEXITCODE -ne 0) { throw "Internal flash provisioning failed (exit $LASTEXITCODE)." }

Write-Host '=== [2/2] Initializing QSPI Metadata Subsectors (0x909FD000..0x909FFFFF) & Floor @ 0x909FE000 ===' -ForegroundColor Cyan
# Erase ONLY the 3 metadata 4 KiB subsectors (0x909FD000..0x909FFFFF); NEVER touch fonts or settings!
& $programmer -c port=SWD -el $loader -e '[0x909FD000 0x909FFFFF]'
if ($LASTEXITCODE -ne 0) { throw "QSPI metadata subsector erase failed (exit $LASTEXITCODE)." }

& $programmer -c port=SWD -el $loader -w $floorFile 0x909FE000 -v -rst
if ($LASTEXITCODE -ne 0) { throw "QSPI version-floor provisioning failed (exit $LASTEXITCODE)." }

Write-Host 'PASS: Initial SWD SBSFU provisioning verified and reset (fonts & settings untouched, RDP=L0 preserved).' -ForegroundColor Green
