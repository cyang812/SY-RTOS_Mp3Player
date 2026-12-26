$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$py = Join-Path $root 'tests\.build\sbsfu-python\Scripts\python.exe'
$prep = Join-Path $root 'third_party\sbsfu\upstream\Middlewares\ST\STM32_Secure_Engine\Utilities\KeysAndImages\prepareimage.py'
$builder = Join-Path $root 'tools\sbsfu\build-secure.ps1'
$verifier = Join-Path $root 'tools\sbsfu\verify-image.py'
$provisioner = Join-Path $root 'tools\sbsfu\provision-secure.ps1'
$sampleKey = Join-Path $root 'third_party\sbsfu\upstream\Projects\STM32F769I-Discovery\Applications\2_Images_OSC\2_Images_SECoreBin\Binary\ECCKEY1.txt'

$work = Join-Path ([IO.Path]::GetTempPath()) ('sy-sbsfu-tooling-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null

function Invoke-PsIsolated([string]$Script, [string]$Arguments) {
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $start.Arguments = '-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + $Script + '" ' + $Arguments
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $proc = [Diagnostics.Process]::Start($start)
    try {
        $out = $proc.StandardOutput.ReadToEnd() + $proc.StandardError.ReadToEnd()
        $proc.WaitForExit()
        return @{ ExitCode = $proc.ExitCode; Output = $out }
    } finally {
        $proc.Dispose()
    }
}

try {
    # 1. build-secure.ps1 MUST refuse missing key, ST sample key, and invalid semantic AppVersion
    $r = Invoke-PsIsolated $builder "-KeyPath `"$work\missing.pem`" -Version 1"
    if ($r.ExitCode -eq 0 -or $r.Output -notmatch 'SBSFU_KEY_MISSING') {
        throw "Expected missing-key failure: $($r.Output)"
    }
    $r = Invoke-PsIsolated $builder "-KeyPath `"$sampleKey`" -Version 1"
    if ($r.ExitCode -eq 0 -or $r.Output -notmatch 'SBSFU_SAMPLE_KEY_FORBIDDEN') {
        throw "Expected sample-key refusal: $($r.Output)"
    }
    $keyA = Join-Path $work 'keyA.pem'
    $keyB = Join-Path $work 'keyB.pem'
    & $py $prep keygen -k $keyA -t ecdsa-p256 | Out-Null
    & $py $prep keygen -k $keyB -t ecdsa-p256 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Temp keygen failed.' }

    foreach ($badVer in @('1.2', '01.0.0', '65536.0.0', '1.2.x')) {
        $r = Invoke-PsIsolated $builder "-KeyPath `"$keyA`" -SecurityCounter 1 -AppVersion `"$badVer`""
        if ($r.ExitCode -eq 0 -or $r.Output -notmatch 'SBSFU_APP_VERSION_INVALID') {
            throw "Expected invalid AppVersion '$badVer' refusal: $($r.Output)"
        }
    }
    'PASS: build-secure refuses missing keys, ST sample key, and malformed AppVersion.'

    # 2. Build default v1 bundle plus decoupled semantic-version bundles (1.2.3 & 1.2.4 sharing security counter 2)
    $bundleDir = Join-Path $work 'bundle_v1'
    & $builder -KeyPath $keyA -Version 1 -InitialFloor 1 -OutputDir $bundleDir
    if ($LASTEXITCODE -ne 0) { throw 'Real secure build/sign v1 failed.' }

    $bundleSemver = Join-Path $work 'bundle_1_2_3'
    & $builder -KeyPath $keyA -SecurityCounter 2 -AppVersion '1.2.3' -InitialFloor 1 -OutputDir $bundleSemver
    if ($LASTEXITCODE -ne 0) { throw 'Real secure build/sign 1.2.3 (sec 2) failed.' }
    $semverManifest = Get-Content -LiteralPath (Join-Path $bundleSemver 'manifest.json') -Raw | ConvertFrom-Json
    if ($semverManifest.appVersion -ne '1.2.3' -or $semverManifest.securityCounter -ne 2 -or ($semverManifest.appPayloadBytes % 4) -ne 0) {
        throw "Manifest mismatch: appVersion=$($semverManifest.appVersion) securityCounter=$($semverManifest.securityCounter) payload=$($semverManifest.appPayloadBytes)"
    }
    $semverSfb = Join-Path $bundleSemver 'SY-RTOS-MP3Player_v1.2.3-sec2.sfb'
    if (!(Test-Path -LiteralPath $semverSfb -PathType Leaf)) {
        throw "Expected semantic-versioned .sfb: $semverSfb"
    }

    $bundlePatch = Join-Path $work 'bundle_1_2_4'
    & $builder -KeyPath $keyA -SecurityCounter 2 -AppVersion '1.2.4' -InitialFloor 1 -OutputDir $bundlePatch
    if ($LASTEXITCODE -ne 0) { throw 'Same-security-counter patch build 1.2.4 (sec 2) failed.' }
    'PASS: decoupled semantic AppVersion (1.2.3 & 1.2.4 sharing security counter 2) built and verified.'

    $sfb = Join-Path $bundleDir 'SY-RTOS-MP3Player_v1.sfb'
    $sfbBytes = [IO.File]::ReadAllBytes($sfb)

    # 3. Negative cryptographic & structural image checks against real verifier
    function Assert-VerifyFails([string]$Label, [string]$Key, [string]$Path, [string]$ExtraArgs = '') {
        $start = New-Object System.Diagnostics.ProcessStartInfo
        $start.FileName = $py
        $start.Arguments = "`"$verifier`" verify --key `"$Key`" --sfb `"$Path`" $ExtraArgs"
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        $proc = [Diagnostics.Process]::Start($start)
        try {
            $out = $proc.StandardOutput.ReadToEnd() + $proc.StandardError.ReadToEnd()
            $proc.WaitForExit()
            if ($proc.ExitCode -eq 0) { throw "Negative check unexpectedly passed: $Label ($out)" }
        } finally {
            $proc.Dispose()
        }
    }

    # 3a0. Embedded AppVersion mismatch MUST fail verification
    Assert-VerifyFails 'app-version-mismatch' $keyA $semverSfb '--expected-version 2 --expected-app-version 1.2.4'

    # 3a. Wrong verification key
    Assert-VerifyFails 'wrong-key' $keyB $sfb

    # 3b. Unsigned (zeroed signature)
    $tmp = Join-Path $work 'unsigned.sfb'
    $buf = [byte[]]$sfbBytes.Clone()
    for ($i = 128; $i -lt 192; $i++) { $buf[$i] = 0 }
    [IO.File]::WriteAllBytes($tmp, $buf)
    Assert-VerifyFails 'unsigned' $keyA $tmp

    # 3c. Tampered payload byte
    $tmp = Join-Path $work 'tampered_payload.sfb'
    $buf = [byte[]]$sfbBytes.Clone()
    $buf[2048] = $buf[2048] -bxor 0x01
    [IO.File]::WriteAllBytes($tmp, $buf)
    Assert-VerifyFails 'tampered-payload' $keyA $tmp

    # 3d. Tampered header version byte
    $tmp = Join-Path $work 'tampered_ver.sfb'
    $buf = [byte[]]$sfbBytes.Clone()
    $buf[6] = 2
    [IO.File]::WriteAllBytes($tmp, $buf)
    Assert-VerifyFails 'tampered-version' $keyA $tmp

    # 3e. Truncated .sfb
    $tmp = Join-Path $work 'truncated.sfb'
    [IO.File]::WriteAllBytes($tmp, $sfbBytes[0..($sfbBytes.Length - 17)])
    Assert-VerifyFails 'truncated' $keyA $tmp

    # 3f. Signed image with invalid vectors (SP=0x20000000, non-Thumb PC) MUST be rejected
    $badVecApp = Join-Path $work 'badvec.bin'
    $badVecBytes = New-Object byte[] 4096
    [Array]::Copy([BitConverter]::GetBytes([uint32]0x20000000), 0, $badVecBytes, 0, 4)
    [Array]::Copy([BitConverter]::GetBytes([uint32]0x08040408), 0, $badVecBytes, 4, 4)
    [IO.File]::WriteAllBytes($badVecApp, $badVecBytes)
    $badSign = Join-Path $work 'badvec.sha256'
    $badSfb  = Join-Path $work 'badvec.sfb'
    & $py $prep sha256 $badVecApp $badSign | Out-Null
    & $py $prep pack -m SFU1 -k $keyA -p 1 -r 44 -v 2 -f $badVecApp -t $badSign -o 1024 $badSfb | Out-Null
    Assert-VerifyFails 'invalid-vectors' $keyA $badSfb

    # 3g. Signed image with oversized payload (> 785408 B) MUST be rejected
    $bigApp = Join-Path $work 'oversized.bin'
    $bigBytes = New-Object byte[] (785408 + 16)
    [Array]::Copy([BitConverter]::GetBytes([uint32]0x20010000), 0, $bigBytes, 0, 4)
    [Array]::Copy([BitConverter]::GetBytes([uint32]0x08040409), 0, $bigBytes, 4, 4)
    [IO.File]::WriteAllBytes($bigApp, $bigBytes)
    $bigSign = Join-Path $work 'oversized.sha256'
    $bigSfb  = Join-Path $work 'oversized.sfb'
    & $py $prep sha256 $bigApp $bigSign | Out-Null
    & $py $prep pack -m SFU1 -k $keyA -p 1 -r 44 -v 2 -f $bigApp -t $bigSign -o 1024 $bigSfb | Out-Null
    Assert-VerifyFails 'oversized-payload' $keyA $bigSfb

    # 3h. Signed image with unsupported magic (SFU2) MUST be rejected
    $sfu2Sfb = Join-Path $work 'sfu2.sfb'
    $goodApp = Join-Path $work 'good.bin'
    $goodBytes = New-Object byte[] 4096
    [Array]::Copy([BitConverter]::GetBytes([uint32]0x20010000), 0, $goodBytes, 0, 4)
    [Array]::Copy([BitConverter]::GetBytes([uint32]0x08040409), 0, $goodBytes, 4, 4)
    [IO.File]::WriteAllBytes($goodApp, $goodBytes)
    $goodSign = Join-Path $work 'good.sha256'
    & $py $prep sha256 $goodApp $goodSign | Out-Null
    & $py $prep pack -m SFU2 -k $keyA -p 1 -r 44 -v 2 -f $goodApp -t $goodSign -o 1024 $sfu2Sfb | Out-Null
    Assert-VerifyFails 'unsupported-magic-SFU2' $keyA $sfu2Sfb

    # 3i. Signed image with non-4-byte-aligned payload size MUST be rejected
    $unalignedApp = Join-Path $work 'unaligned.bin'
    $unalignedBytes = New-Object byte[] 4097
    [Array]::Copy([BitConverter]::GetBytes([uint32]0x20010000), 0, $unalignedBytes, 0, 4)
    [Array]::Copy([BitConverter]::GetBytes([uint32]0x08040409), 0, $unalignedBytes, 4, 4)
    [IO.File]::WriteAllBytes($unalignedApp, $unalignedBytes)
    $unalignedSign = Join-Path $work 'unaligned.sha256'
    $unalignedSfb  = Join-Path $work 'unaligned.sfb'
    & $py $prep sha256 $unalignedApp $unalignedSign | Out-Null
    & $py $prep pack -m SFU1 -k $keyA -p 1 -r 44 -v 2 -f $unalignedApp -t $unalignedSign -o 1024 $unalignedSfb | Out-Null
    Assert-VerifyFails 'unaligned-payload' $keyA $unalignedSfb
    'PASS: verifier rejected wrong-key, unsigned, tampered, truncated, invalid-vector, oversized, SFU2, and unaligned images.'

    # 4. provision-secure.ps1 MUST refuse by default, allow safe -WhatIf preview, and refuse non-interactive confirm
    $r = Invoke-PsIsolated $provisioner "-BundleDir `"$bundleDir`""
    if ($r.ExitCode -eq 0 -or $r.Output -notmatch 'SECURE_PROVISION_CONFIRMATION_REQUIRED') {
        throw "Default provisioner did not fail closed: $($r.Output)"
    }
    $r = Invoke-PsIsolated $provisioner "-BundleDir `"$bundleDir`" -ConfirmProvision -WhatIf"
    if ($r.ExitCode -ne 0 -or $r.Output -match 'Programming SBSFU') {
        throw "Provisioner -WhatIf failed or went past preview: $($r.Output)"
    }
    $r = Invoke-PsIsolated $provisioner "-BundleDir `"$bundleDir`" -ConfirmProvision"
    if ($r.ExitCode -eq 0 -or $r.Output -notmatch 'PSInvalidOperationException,provision-secure\.ps1') {
        throw "Non-interactive provisioner did not require confirmation: $($r.Output)"
    }
    'PASS: provision-secure fails closed by default, previews safely with -WhatIf, and refuses silent non-interactive flashing.'
} finally {
    [IO.Directory]::Delete($work, $true)
}
