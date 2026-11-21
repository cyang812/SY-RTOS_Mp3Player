param(
    [ValidateSet('Storage', 'Decoder', 'Dma', 'Player', 'Diagnostics', 'Evidence', 'All')][string]$Suite = 'Storage',
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Debug'
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if ($Suite -eq 'All') {
    foreach ($part in @('Storage', 'Decoder', 'Dma', 'Player', 'Diagnostics', 'Evidence')) {
        & $PSCommandPath -Suite $part -Configuration $Configuration
    }
    "PASS: All/$Configuration."
    return
}
$root = Split-Path -Parent $PSScriptRoot
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio locator is not installed.' }
$installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $installation) { throw 'Visual C++ build tools were not found.' }
$vcvars = Join-Path $installation 'VC\Auxiliary\Build\vcvars64.bat'
$build = Join-Path $PSScriptRoot ".build\$Configuration"
[IO.Directory]::CreateDirectory($build) | Out-Null
$optimization = if ($Configuration -eq 'Debug') { '/Od' } else { '/O2' }
$storageTests = @(
    @{ Name = 'stream-buffer'; Sources = @('tests\stream_buffer_test.c', 'app\stream_buffer.c') },
    @{ Name = 'id3-skip'; Sources = @('tests\id3_skip_test.c', 'middleware\id3_skip.c') },
    @{ Name = 'track-reader'; Sources = @('tests\track_reader_test.c', 'middleware\track_reader.c', 'middleware\id3_skip.c') },
    @{ Name = 'sd-diskio'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\sd_diskio_test.c', 'bsp\sd_diskio.c') }
)
$defines = ''
$core = @('mp3dec.c','mp3tabs.c','real\bitstream.c','real\dct32.c',
          'real\dequant.c','real\dqchan.c','real\huffman.c','real\hufftabs.c',
          'real\imdct.c','real\polyphase.c','real\scalfact.c','real\stproc.c',
          'real\subband.c','real\trigtabs.c') | ForEach-Object { 'third_party\helix\' + $_ }
if ($Suite -eq 'Decoder') {
    $tests = @(
        @{ Name = 'helix-port'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\helix_port_test.c') },
        @{ Name = 'mp3-reference'; Architecture = 'x86'; Defines = '/DHELIX_REFERENCE=1'; Sources = @('tests\mp3_stream_test.c','tests\mp3_fixture.c','third_party\helix\real\buffers.c') + $core },
        @{ Name = 'mp3-stream'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\mp3_stream_test.c','tests\mp3_fixture.c','middleware\mp3_stream.c','middleware\helix\helix_memory.c') + $core }
    )
} elseif ($Suite -eq 'Dma') {
    $tests = @(
        @{ Name = 'audio-dma-state'; Sources = @('tests\audio_dma_state_test.c','bsp\audio_dma_state.c') },
        @{ Name = 'wm8994-io'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\wm8994_io_test.c','third_party\wm8994-port\wm8994.c','bsp\codec_delay.c') }
    )
} elseif ($Suite -eq 'Player') {
    $tests = @(
        @{ Name = 'player'; Sources = @('tests\player_test.c','app\player.c','app\stream_buffer.c') },
        @{ Name = 'player-real-decoder'; Defines = '/DSY_HELIX_HOST_TEST=1 /DPLAYER_USE_HELIX=1'; Sources = @('tests\player_test.c','tests\mp3_fixture.c','app\player.c','app\stream_buffer.c','middleware\mp3_stream.c','middleware\helix\helix_memory.c') + $core }
    )
} elseif ($Suite -eq 'Diagnostics') {
    $tests = @(
        @{ Name = 'console'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\console_test.c', 'bsp\console.c') },
        @{ Name = 'status-report'; Defines = ('/I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\status_report_test.c', 'app\status_report.c') }
    )
} elseif ($Suite -eq 'Evidence') {
    $tests = @(
        @{ Name = 'acceptance-fixtures'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\acceptance_fixture.c','tests\mp3_fixture.c','middleware\id3_skip.c','middleware\mp3_stream.c','middleware\helix\helix_memory.c') + $core }
    )
} else {
    $tests = $storageTests
}
foreach ($test in $tests) {
    $architecture = if ($test.Architecture -eq 'x86') { 'vcvars32.bat' } else { 'vcvars64.bat' }
    $vcvars = Join-Path $installation ('VC\Auxiliary\Build\' + $architecture)
    $defines = if ($test.Defines) { $test.Defines } else { '' }
    $sources = ($test.Sources | ForEach-Object { '"' + (Join-Path $root $_) + '"' }) -join ' '
    $exe = Join-Path $build ($test.Name + '.exe')
    $command = 'call "{0}" >nul && cd /d "{1}" && cl /nologo /std:c11 /W4 /WX {2} /I"{3}\app" /I"{3}\bsp" /I"{3}\config" /I"{3}\middleware" /I"{3}\middleware\fatfs" /I"{3}\third_party\sy-rtos\kernel" /I"{3}\third_party\stm32cubef7\Middlewares\Third_Party\FatFs\src" /I"{3}\third_party\helix\real" /I"{3}\third_party\helix\pub" /I"{3}\third_party\wm8994-port" /I"{3}\third_party\stm32cubef7\Drivers\BSP\Components\Common" {6} {4} /Fe"{5}" && "{5}"' -f $vcvars, $build, $optimization, $root, $sources, $exe, $defines
    $log = Join-Path $build ($test.Name + '.log')
    & $env:ComSpec /c $command 2>&1 | Tee-Object -FilePath $log
    if ($LASTEXITCODE -ne 0) { throw "$Suite/$($test.Name) failed (exit $LASTEXITCODE)." }
}
if ($Suite -eq 'Decoder') {
    $reference = @(Select-String -LiteralPath (Join-Path $build 'mp3-reference.log') -Pattern '^PCM ' | ForEach-Object Line)
    $ported = @(Select-String -LiteralPath (Join-Path $build 'mp3-stream.log') -Pattern '^PCM ' | ForEach-Object Line)
    if ($reference.Count -ne 3 -or @(Compare-Object $reference $ported).Count -ne 0) {
        throw 'Ported PCM does not match the unchanged x86 reference.'
    }
    'PASS: all three PCM fingerprints match the x86 reference.'
}
if ($Suite -eq 'Evidence') {
    & python -B (Join-Path $PSScriptRoot 'evidence_test.py')
    if ($LASTEXITCODE -ne 0) { throw "Evidence/Python failed (exit $LASTEXITCODE)." }
}
"PASS: $Suite/$Configuration ($($tests.Count) executables)."
