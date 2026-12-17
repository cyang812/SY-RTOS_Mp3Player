[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$KeyPath,
    [Parameter(Mandatory = $true)][ValidateRange(1, 65535)][uint16]$Version,
    [ValidateRange(0, 65535)][uint16]$InitialFloor = 0,
    [string]$OutputDir = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$iar = 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe'
$py = Join-Path $root 'tests\.build\sbsfu-python\Scripts\python.exe'
$prep = Join-Path $root 'third_party\sbsfu\upstream\Middlewares\ST\STM32_Secure_Engine\Utilities\KeysAndImages\prepareimage.py'
$verifier = Join-Path $PSScriptRoot 'verify-image.py'
$sampleKey = Join-Path $root 'third_party\sbsfu\upstream\Projects\STM32F769I-Discovery\Applications\2_Images_OSC\2_Images_SECoreBin\Binary\ECCKEY1.txt'

foreach ($required in @($iar, $py, $prep, $verifier)) {
    if (!(Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "SBSFU_TOOL_MISSING: Required tool not found: $required"
    }
}
if (!(Test-Path -LiteralPath $KeyPath -PathType Leaf)) {
    throw "SBSFU_KEY_MISSING: Signing key not found: $KeyPath"
}
$resolvedKey = (Resolve-Path -LiteralPath $KeyPath).Path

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

$keyHash = Get-Sha256Hex $resolvedKey

# Guard 1: Refuse ST's sample key or any key inside third_party\sbsfu
if ($resolvedKey -like ((Join-Path $root 'third_party\sbsfu') + '\*')) {
    throw 'SBSFU_SAMPLE_KEY_FORBIDDEN: Do not use keys inside third_party\sbsfu as this project trust anchor.'
}
if (Test-Path -LiteralPath $sampleKey -PathType Leaf) {
    $sampleHash = Get-Sha256Hex $sampleKey
    if ($keyHash -eq $sampleHash) {
        throw 'SBSFU_SAMPLE_KEY_FORBIDDEN: Signing key matches ST sample ECCKEY1.txt; generate a project key outside tracked files.'
    }
}

# Guard 2: Refuse git-tracked signing private keys (keys outside the repository are always allowed)
if ($resolvedKey.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) {
    $relKey = $resolvedKey.Substring($root.Length + 1)
    $tracked = & git -C $root ls-files --full-name -- $relKey
    if ($LASTEXITCODE -eq 0 -and $tracked) {
        throw "SBSFU_TRACKED_KEY_FORBIDDEN: Signing private key must stay outside tracked git files: $resolvedKey"
    }
}

if ($InitialFloor -eq 0) {
    $InitialFloor = $Version
}
if ($InitialFloor -gt $Version) {
    throw "SBSFU_FLOOR_INVALID: InitialFloor ($InitialFloor) cannot exceed initial image Version ($Version)."
}

if (!$OutputDir) {
    $OutputDir = Join-Path $root 'iar\Secure\Signed'
}
[IO.Directory]::CreateDirectory($OutputDir) | Out-Null

# 1. Extract public-key fingerprint (non-secret) and generate SE public-key assembly
$pubFingerprint = (& $py $verifier pubkey-fingerprint --key $resolvedKey).Trim()
if ($LASTEXITCODE -ne 0 -or !$pubFingerprint) {
    throw 'SBSFU_KEY_INVALID: Failed to parse ECDSA P-256 signing key.'
}

$genDir = Join-Path $root 'iar\sbsfu\generated'
[IO.Directory]::CreateDirectory($genDir) | Out-Null
$seKeyAsm = Join-Path $genDir 'se_key.s'
$asmLines = & $py $prep trans -k $resolvedKey -f SE_ReadKey_1_Pub -a IAR -v V7M
if ($LASTEXITCODE -ne 0) {
    throw 'SBSFU_KEY_TRANSLATE_FAILED: prepareimage.py trans failed.'
}
(@("`tsection .SE_Key_Data:CODE") + $asmLines + @('    END')) | Set-Content -LiteralPath $seKeyAsm -Encoding ASCII

# 2. Build SECoreBin, SBSFU, and relocated Secure Player (all --fpu=None, warnings-as-errors)
Write-Host '=== [1/3] Building SECoreBin (STM32F746NG, --fpu=None) ===' -ForegroundColor Cyan
& $iar (Join-Path $root 'iar\sbsfu\SECoreBin.ewp') -make Debug
if ($LASTEXITCODE -ne 0) { throw "SECoreBin build failed (exit $LASTEXITCODE)." }

Write-Host '=== [2/3] Building SBSFU (STM32F746NG, --fpu=None, NO-SWAP, QSPI staging) ===' -ForegroundColor Cyan
& $iar (Join-Path $root 'iar\sbsfu\SBSFU.ewp') -make Debug
if ($LASTEXITCODE -ne 0) { throw "SBSFU build failed (exit $LASTEXITCODE)." }

Write-Host '=== [3/3] Building Relocated Secure Player (VTOR=0x08040400, --fpu=None) ===' -ForegroundColor Cyan
& $iar (Join-Path $root 'iar\SY-RTOS-MP3Player.ewp') -make Secure
if ($LASTEXITCODE -ne 0) { throw "Secure Player build failed (exit $LASTEXITCODE)." }

$seMap  = Join-Path $root 'iar\sbsfu\Debug\List\SECoreBin.map'
$sbMap  = Join-Path $root 'iar\sbsfu\Debug\List\SBSFU.map'
$appMap = Join-Path $root 'iar\Secure\List\SY-RTOS-MP3Player.map'
$sbBin  = Join-Path $root 'iar\sbsfu\Debug\Exe\SBSFU.bin'
$appBin = Join-Path $root 'iar\Secure\Exe\SY-RTOS-MP3Player.bin'

& $py $verifier check-maps --se-map $seMap --sb-map $sbMap --app-map $appMap
if ($LASTEXITCODE -ne 0) { throw 'Memory map invariant verification failed.' }

# 3. Sign native .sfb and 1 KiB header via official ST prepareimage.py (ECDSA-P256 + SHA-256 clear)
$tag     = "v$Version"
$signTmp = Join-Path $OutputDir "SY-RTOS-MP3Player_$tag.sha256"
$sfbOut  = Join-Path $OutputDir "SY-RTOS-MP3Player_$tag.sfb"
$hdrOut  = Join-Path $OutputDir "SY-RTOS-MP3Player_${tag}_header.bin"
$merged  = Join-Path $OutputDir "SBSFU_SY-RTOS-MP3Player_$tag.bin"
$floor   = Join-Path $OutputDir "sbsfu_floor_v$InitialFloor.bin"

& $py $prep sha256 $appBin $signTmp
if ($LASTEXITCODE -ne 0) { throw 'prepareimage.py sha256 failed.' }

& $py $prep pack -m SFU1 -k $resolvedKey -p 1 -r 44 -v $Version -f $appBin -t $signTmp -o 1024 $sfbOut
if ($LASTEXITCODE -ne 0) { throw 'prepareimage.py pack failed.' }

& $py $prep header -m SFU1 -k $resolvedKey -p 1 -r 44 -v $Version -f $appBin -t $signTmp -o 1024 $hdrOut
if ($LASTEXITCODE -ne 0) { throw 'prepareimage.py header failed.' }

Remove-Item -LiteralPath $signTmp -Force

# 4. Assemble initial SWD provisioning binary: SBSFU @ 0x08000000 + 0xFF pad + signed .sfb @ 0x08040000
$slotOffset = 0x00040000
$sbBytes  = [IO.File]::ReadAllBytes($sbBin)
$sfbBytes = [IO.File]::ReadAllBytes($sfbOut)
if ($sbBytes.Length -gt $slotOffset) {
    throw "SBSFU.bin ($($sbBytes.Length) B) exceeds 256 KiB boot budget ($slotOffset B)."
}
$mergedBytes = New-Object byte[] ($slotOffset + $sfbBytes.Length)
for ($i = $sbBytes.Length; $i -lt $slotOffset; $i++) { $mergedBytes[$i] = 0xFF }
[Array]::Copy($sbBytes, 0, $mergedBytes, 0, $sbBytes.Length)
[Array]::Copy($sfbBytes, 0, $mergedBytes, $slotOffset, $sfbBytes.Length)
[IO.File]::WriteAllBytes($merged, $mergedBytes)

# 5. Generate initial SWD version-floor record (40 bytes for QSPI 0x909FE000)
& $py $verifier make-floor --version $InitialFloor --out $floor
if ($LASTEXITCODE -ne 0) { throw 'Failed to generate initial version-floor record.' }

# 6. Cryptographically verify all outputs before declaring build success
& $py $verifier verify --key $resolvedKey --sfb $sfbOut --merged $merged --sbsfu-bin $sbBin --floor-bin $floor --expected-version $Version --expected-floor $InitialFloor
if ($LASTEXITCODE -ne 0) { throw 'Post-sign cryptographic verification failed.' }

# 7. Write non-secret build manifest
$manifest = [ordered]@{
    target                 = 'STM32F746G-Discovery (STM32F746NGH6, --fpu=None)'
    profile                = 'learning (RDP=0, WRP=off, IWDG=off, MPU=on, SWD=preserved)'
    cryptoScheme           = 'SECBOOT_ECCDSA_WITHOUT_ENCRYPT_SHA256 (SFU_CLEAR_IMAGE, SFU_NO_SWAP)'
    version                = [int]$Version
    initialFloor           = [int]$InitialFloor
    publicKeySha256        = $pubFingerprint
    sbsfuBytes             = $sbBytes.Length
    appPayloadBytes        = (Get-Item -LiteralPath $appBin).Length
    sfbBytes               = $sfbBytes.Length
    mergedProvisionBytes   = $mergedBytes.Length
    artifacts              = [ordered]@{
        uartUpdateSfb      = [ordered]@{ file = (Split-Path -Leaf $sfbOut); sha256 = (Get-Sha256Hex $sfbOut) }
        activeHeaderBin    = [ordered]@{ file = (Split-Path -Leaf $hdrOut); sha256 = (Get-Sha256Hex $hdrOut) }
        swdProvisionBin    = [ordered]@{ file = (Split-Path -Leaf $merged); address = '0x08000000'; sha256 = (Get-Sha256Hex $merged) }
        swdFloorRecordBin  = [ordered]@{ file = (Split-Path -Leaf $floor); qspiAddress = '0x909FE000'; sha256 = (Get-Sha256Hex $floor) }
    }
    debugSymbols           = [ordered]@{
        seCoreElf          = 'iar\sbsfu\Debug\Exe\SECoreBin.out'
        sbsfuElf           = 'iar\sbsfu\Debug\Exe\SBSFU.out'
        securePlayerElf    = 'iar\Secure\Exe\SY-RTOS-MP3Player.out'
    }
}
$manifestPath = Join-Path $OutputDir 'manifest.json'
$manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $manifestPath -Encoding ASCII

Write-Host "`nPASS: Secure SBSFU bundle built and cryptographically verified." -ForegroundColor Green
Write-Host "  Version        : v$Version (initial floor v$InitialFloor)"
Write-Host "  Public key FP  : $pubFingerprint"
Write-Host "  UART .sfb      : $sfbOut ($($sfbBytes.Length) B)"
Write-Host "  SWD provision  : $merged ($($mergedBytes.Length) B @ 0x08000000)"
Write-Host "  SWD floor rec  : $floor (40 B @ 0x909FE000)"
Write-Host "  Manifest       : $manifestPath"
