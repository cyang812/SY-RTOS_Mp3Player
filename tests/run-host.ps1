param(
    [ValidateSet('Storage', 'Decoder', 'Dma', 'Player', 'Diagnostics', 'Evidence', 'Ui', 'Net', 'Boot', 'All')][string]$Suite = 'Storage',
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Debug',
    [string]$Case = ''
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if ($Suite -eq 'All') {
    $parts = @('Storage', 'Decoder', 'Dma', 'Player', 'Diagnostics', 'Evidence', 'Ui', 'Net')
    if (Test-Path -LiteralPath (Join-Path (Split-Path -Parent $PSScriptRoot) 'third_party\sbsfu\upstream')) {
        $parts += 'Boot'
    }
    foreach ($part in $parts) {
        & $PSCommandPath -Suite $part -Configuration $Configuration
    }
    "PASS: All/$Configuration."
    return
}
$root = Split-Path -Parent $PSScriptRoot
$installation = ''
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path -LiteralPath $vswhere) {
    $installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($LASTEXITCODE -ne 0) { $installation = '' }
}
if (-not $installation) {
    $candidates = Get-ChildItem -Path 'C:\Program Files\Microsoft Visual Studio\*\*\VC\Auxiliary\Build\vcvars64.bat', 'C:\Program Files (x86)\Microsoft Visual Studio\*\*\VC\Auxiliary\Build\vcvars64.bat' -ErrorAction SilentlyContinue | Sort-Object FullName -Descending
    if ($candidates) {
        $installation = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $candidates[0].FullName)))
    }
}
if (-not $installation) { throw 'Visual C++ build tools were not found.' }
$vcvars = Join-Path $installation 'VC\Auxiliary\Build\vcvars64.bat'
$build = Join-Path $PSScriptRoot ".build\$Configuration"
[IO.Directory]::CreateDirectory($build) | Out-Null
$optimization = if ($Configuration -eq 'Debug') { '/Od' } else { '/O2' }
$storageTests = @(
    @{ Name = 'track-metadata'; Sources = @('tests\storage\track_metadata_test.c', 'middleware\storage\track_metadata.c', 'middleware\ui\lyrics.c', 'middleware\decoders\id3_skip.c', 'middleware\storage\filesystem_path.c', 'middleware\ui\text_encoding.c') },
    @{ Name = 'lyrics'; Sources = @('tests\ui\lyrics_test.c', 'middleware\ui\lyrics.c', 'middleware\ui\text_encoding.c') },
    @{ Name = 'library'; Sources = @('tests\storage\library_test.c', 'middleware\storage\playlist.c', 'middleware\storage\library.c', 'middleware\decoders\audio_format.c', 'middleware\ui\text_encoding.c', 'middleware\storage\filesystem_path.c') },
    @{ Name = 'playlist'; Sources = @('tests\storage\playlist_test.c', 'middleware\storage\playlist.c', 'middleware\storage\library.c', 'middleware\decoders\audio_format.c', 'middleware\ui\text_encoding.c', 'middleware\storage\filesystem_path.c') },
    @{ Name = 'persist-store'; Sources = @('tests\storage\persist_store_test.c', 'middleware\storage\persist_store.c', 'middleware\ui\text_encoding.c') },
    @{ Name = 'sbsfu-version'; Defines = ('/I"{0}\boot" /I"{0}\boot\shared"' -f $root); Sources = @('tests\sbsfu\sbsfu_version_test.c', 'boot\shared\sbsfu_version.c') },
    @{ Name = 'sleep-timer'; Sources = @('tests\system\sleep_timer_test.c', 'middleware\time\sleep_timer.c') },
    @{ Name = 'alarm-clock'; Sources = @('tests\system\alarm_clock_test.c', 'middleware\time\alarm_clock.c') },
    @{ Name = 'audio-eq'; Sources = @('tests\audio\audio_eq_test.c', 'middleware\audio\audio_eq.c') },
    @{ Name = 'text-encoding'; Sources = @('tests\ui\text_encoding_test.c', 'middleware\ui\text_encoding.c') },
    @{ Name = 'stream-buffer'; Sources = @('tests\system\stream_buffer_test.c', 'app\stream_buffer.c') },
    @{ Name = 'id3-skip'; Sources = @('tests\decoder\id3_skip_test.c', 'middleware\decoders\id3_skip.c') },
    @{ Name = 'track-reader'; Sources = @('tests\storage\track_reader_test.c', 'middleware\storage\track_reader.c', 'middleware\decoders\id3_skip.c', 'middleware\ui\text_encoding.c', 'middleware\storage\filesystem_path.c') },
    @{ Name = 'sd-diskio'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\storage\sd_diskio_test.c', 'bsp\sd_diskio.c') },
    @{ Name = 'usb-msc'; Sources = @('tests\storage\usb_msc_test.c', 'middleware\storage\usb_msc_bot.c') }
)
$defines = ''
$core = @('mp3dec.c','mp3tabs.c','real\bitstream.c','real\dct32.c',
          'real\dequant.c','real\dqchan.c','real\huffman.c','real\hufftabs.c',
          'real\imdct.c','real\polyphase.c','real\scalfact.c','real\stproc.c',
          'real\subband.c','real\trigtabs.c') | ForEach-Object { 'third_party\helix\' + $_ }
$aacCore = @('aacdec.c','aactabs.c','aac_bitstream.c','dct4.c','decelmnt.c',
             'aac_dequant.c','fft.c','filefmt.c','aac_huffman.c','aac_hufftabs.c',
             'aac_imdct.c','noiseless.c','pns.c','aac_stproc.c','tns.c',
             'aac_trigtabs.c') | ForEach-Object { 'third_party\helix-aac\' + $_ }
$decoderCommon = @('middleware\decoders\audio_decoder.c','middleware\decoders\decoder_sdram.c',
                   'middleware\decoders\wav_ext_stream.c','middleware\decoders\aiff_stream.c',
                   'middleware\decoders\flac_stream.c','middleware\decoders\alac_decode.c',
                   'middleware\decoders\m4a_stream.c','middleware\decoders\ape_stream.c',
                   'middleware\helix\helix_aac_memory.c') + $aacCore
if ($Suite -eq 'Boot') {
    $sbsfu = Join-Path $root 'third_party\sbsfu\upstream'
    $sbsfuApp = Join-Path $sbsfu 'Projects\STM32F769I-Discovery\Applications\2_Images_OSC'
    $bootDefines = '/I"{0}\boot" /I"{0}\boot\shared" /I"{0}\boot\config" /I"{0}\tests" /I"{0}\tests\fakes\sbsfu" /I"{1}\2_Images_SECoreBin\Inc" /I"{1}\2_Images_SBSFU\SBSFU\App" /I"{1}\2_Images_SBSFU\SBSFU\Target" /I"{2}\Middlewares\ST\STM32_Secure_Engine\Core"' -f $root, $sbsfuApp, $sbsfu
    $qspiDefines = '/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_SBSFU_QSPI=1 /I"{0}\boot" /I"{0}\boot\shared" /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root
    $handoffDefines = '/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /DTEST_SBSFU_HANDOFF=1 /I"{0}\boot" /I"{0}\boot\shared" /I"{0}\boot\config" /I"{0}\boot\sbsfu" /I"{0}\tests\fakes" /I"{0}\tests\fakes\sbsfu" /I"{1}\2_Images_SBSFU\SBSFU\App" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root, $sbsfuApp
    $flashIntDefines = $handoffDefines + (' /DTEST_SBSFU_FLASH_INT=1 /I"{0}\2_Images_SBSFU\SBSFU\Target" /I"{0}\2_Images_SECoreBin\Inc" /I"{1}\Middlewares\ST\STM32_Secure_Engine\Core"' -f $sbsfuApp, $sbsfu)
    $tests = @(
        @{ Name = 'sbsfu-update'; Defines = $bootDefines; Sources = @('tests\sbsfu\sbsfu_update_test.c','tests\fixtures\sbsfu_fixture.c','boot\shared\sbsfu_update.c','boot\shared\sbsfu_receipt.c','boot\shared\sbsfu_version.c') }
        @{ Name = 'sbsfu-install'; Architecture = 'x86'; Defines = $bootDefines; LinkOptions = '/MANIFEST:EMBED /MANIFESTUAC:"level=''asInvoker'' uiAccess=''false''"'; Sources = @('tests\sbsfu\sbsfu_install_test.c','tests\fixtures\sbsfu_fixture.c','boot\shared\sfu_fwimg_no_swap.c','boot\shared\sbsfu_update.c','boot\shared\sbsfu_receipt.c','boot\shared\sbsfu_version.c') }
        @{ Name = 'sbsfu-common'; Architecture = 'x86'; Defines = ($bootDefines + ' /DTEST_SBSFU_COMMON=1'); LinkOptions = '/MANIFEST:EMBED /MANIFESTUAC:"level=''asInvoker'' uiAccess=''false''"'; Sources = @('tests\sbsfu\sbsfu_common_test.c','tests\fixtures\sbsfu_fixture.c','boot\shared\sfu_fwimg_common.c','boot\shared\sbsfu_update.c','boot\shared\sbsfu_receipt.c','boot\shared\sbsfu_version.c') }
        @{ Name = 'sbsfu-loader'; Architecture = 'x86'; Defines = $bootDefines; LinkOptions = '/MANIFEST:EMBED /MANIFESTUAC:"level=''asInvoker'' uiAccess=''false''"'; Sources = @('tests\sbsfu\sbsfu_loader_test.c','tests\fixtures\sbsfu_fixture.c','boot\shared\sfu_loader.c','boot\shared\sbsfu_update.c','boot\shared\sbsfu_receipt.c','boot\shared\sbsfu_version.c') }
        @{ Name = 'sbsfu-qspi'; Defines = $qspiDefines; Sources = @('tests\sbsfu\sbsfu_qspi_test.c','boot\shared\sbsfu_qspi.c') }
        @{ Name = 'sbsfu-handoff'; Architecture = 'x86'; Defines = $handoffDefines; Sources = @('tests\sbsfu\sbsfu_handoff_test.c','boot\sbsfu\sfu_low_level.c') }
        @{ Name = 'sbsfu-flash-int'; Architecture = 'x86'; Defines = $flashIntDefines; Sources = @('tests\sbsfu\sbsfu_flash_int_test.c','boot\sbsfu\sfu_low_level_flash_int.c') }
    )
} elseif ($Suite -eq 'Decoder') {
    $tests = @(
        @{ Name = 'helix-port'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\decoder\helix_port_test.c') },
        @{ Name = 'mp3-reference'; Architecture = 'x86'; Defines = '/DHELIX_REFERENCE=1'; Sources = @('tests\decoder\mp3_stream_test.c','tests\fixtures\mp3_fixture.c','third_party\helix\real\buffers.c') + $core },
        @{ Name = 'mp3-stream'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\decoder\mp3_stream_test.c','tests\fixtures\mp3_fixture.c','middleware\decoders\mp3_stream.c','middleware\helix\helix_memory.c') + $core },
        @{ Name = 'wav-stream'; Sources = @('tests\decoder\wav_stream_test.c','middleware\decoders\wav_stream.c') },
        @{ Name = 'audio-format'; Sources = @('tests\decoder\audio_format_test.c','middleware\decoders\audio_format.c') },
        @{ Name = 'wav-ext-stream'; Sources = @('tests\decoder\wav_ext_stream_test.c','middleware\decoders\wav_ext_stream.c','middleware\decoders\decoder_sdram.c') },
        @{ Name = 'aiff-stream'; Sources = @('tests\decoder\aiff_stream_test.c','middleware\decoders\aiff_stream.c','middleware\decoders\decoder_sdram.c') },
        @{ Name = 'flac-stream'; Sources = @('tests\decoder\flac_stream_test.c','middleware\decoders\flac_stream.c','middleware\decoders\decoder_sdram.c') },
        @{ Name = 'm4a-stream'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\decoder\m4a_stream_test.c','middleware\decoders\m4a_stream.c','middleware\decoders\alac_decode.c','middleware\decoders\decoder_sdram.c','middleware\helix\helix_aac_memory.c') + $aacCore },
        @{ Name = 'ape-stream'; Sources = @('tests\decoder\ape_stream_test.c','middleware\decoders\ape_stream.c','middleware\decoders\decoder_sdram.c') },
        @{ Name = 'audio-decoder'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\decoder\audio_decoder_test.c','tests\fixtures\mp3_fixture.c','middleware\decoders\audio_format.c','middleware\decoders\mp3_stream.c','middleware\helix\helix_memory.c') + $decoderCommon + $core },
        @{ Name = 'spectrum'; Sources = @('tests\audio\spectrum_test.c','middleware\audio\spectrum.c') }
    )
} elseif ($Suite -eq 'Dma') {
    $tests = @(
        @{ Name = 'board'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /DTEST_BOARD=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\system\board_test.c','bsp\board.c') },
        @{ Name = 'audio-dma-state'; Sources = @('tests\audio\audio_dma_state_test.c','bsp\audio_dma_state.c') },
        @{ Name = 'audio-out'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /DTEST_AUDIO_OUTPUT=1 /wd4068 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\audio\audio_out_test.c','bsp\audio_out.c','bsp\audio_dma_state.c','middleware\audio\audio_eq.c','third_party\wm8994-port\wm8994.c','bsp\codec_delay.c') },
        @{ Name = 'wm8994-io'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\audio\wm8994_io_test.c','third_party\wm8994-port\wm8994.c','bsp\codec_delay.c') },
        @{ Name = 'usb-msc-device'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /DTEST_USB_MSC_DEVICE=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\storage\usb_msc_device_test.c','bsp\usb_msc_device.c','middleware\storage\usb_msc_bot.c') }
    )
} elseif ($Suite -eq 'Player') {
    $tests = @(
        @{ Name = 'player'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\system\player_test.c','app\player.c','app\stream_buffer.c','middleware\audio\net_pcm_ring.c','middleware\decoders\wav_stream.c','middleware\audio\spectrum.c','middleware\storage\playlist.c','middleware\decoders\audio_format.c','middleware\ui\text_encoding.c') + $decoderCommon },
        @{ Name = 'player-real-decoder'; Defines = '/DSY_HELIX_HOST_TEST=1 /DPLAYER_USE_HELIX=1'; Sources = @('tests\system\player_test.c','tests\fixtures\mp3_fixture.c','app\player.c','app\stream_buffer.c','middleware\audio\net_pcm_ring.c','middleware\decoders\wav_stream.c','middleware\audio\spectrum.c','middleware\storage\playlist.c','middleware\decoders\audio_format.c','middleware\ui\text_encoding.c','middleware\decoders\mp3_stream.c','middleware\helix\helix_memory.c') + $decoderCommon + $core }
    )
} elseif ($Suite -eq 'Diagnostics') {
    $tests = @(
        @{ Name = 'console'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\system\console_test.c', 'bsp\console.c') },
        @{ Name = 'os-stack'; Defines = ('/DSTM32F746xx /DTEST_CORE_CONTEXT=1 /DTEST_OS_KERNEL=1 /DOS_MAX_TASKS=4U /DOS_TASK_STACK_WORDS=4096U /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\system\os_stack_test.c', 'third_party\sy-rtos\kernel\os.c') },
        @{ Name = 'status-report'; Defines = ('/I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\system\status_report_test.c', 'app\status_report.c') },
        @{ Name = 'uart-cmd'; Sources = @('tests\system\uart_cmd_test.c', 'app\uart_cmd.c', 'app\app_version.c', 'middleware\time\calendar_time.c', 'middleware\time\alarm_clock.c', 'middleware\decoders\audio_format.c') },
        @{ Name = 'rtc-clock'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /DTEST_RTC_CLOCK=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\system\rtc_clock_test.c', 'bsp\rtc_clock.c', 'middleware\time\calendar_time.c') }
    )
} elseif ($Suite -eq 'Ui') {
    $lvgl = Get-ChildItem -LiteralPath (Join-Path $root 'third_party\lvgl\src') -Recurse -Filter '*.c' |
        ForEach-Object { $_.FullName.Substring($root.Length + 1) }
    $tests = @(
        @{ Name = 'control-bus'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /DTEST_CONTROL_BUS=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\system\control_bus_test.c','bsp\control_bus.c') },
        @{ Name = 'display-startup'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /DTEST_DISPLAY=1 /wd4312 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include" /I"{0}\third_party\stm32cubef7\Drivers\BSP\STM32746G-Discovery" /I"{0}\third_party\stm32cubef7\Drivers\BSP\Components\rk043fn48h"' -f $root); Sources = @('tests\ui\display_startup_test.c','bsp\display.c','bsp\display_touch.c','middleware\ui\boot_splash.c') },
        @{ Name = 'display-dma2d'; Defines = ('/DLV_CONF_INCLUDE_SIMPLE /I"{0}\third_party\lvgl"' -f $root); Sources = @('tests\ui\display_dma2d_test.c','bsp\display_dma2d.c'); VendorSources = $lvgl },
        @{ Name = 'font-pack'; Sources = @('tests\ui\font_pack_test.c','middleware\ui\font_pack.c') },
        @{ Name = 'display-touch'; Sources = @('tests\ui\display_touch_test.c','bsp\display_touch.c') },
        @{ Name = 'ui-gesture'; Sources = @('tests\ui\ui_gesture_test.c','app\ui_gesture.c') },
        @{ Name = 'ui-list-window'; Sources = @('tests\ui\ui_list_window_test.c','app\ui_list_window.c','middleware\decoders\audio_format.c') },
        @{ Name = 'ui-vis-eq'; Defines = ('/DLV_CONF_INCLUDE_SIMPLE /I"{0}\third_party\lvgl"' -f $root); Sources = @('tests\ui\ui_vis_eq_test.c','app\ui_vis_eq.c','app\ui_artwork.c'); VendorSources = $lvgl },
        @{ Name = 'player-ui'; Defines = ('/DLV_CONF_INCLUDE_SIMPLE /I"{0}\third_party\lvgl"' -f $root); Sources = @('tests\ui\player_ui_test.c','app\player_ui.c','app\app_version.c','app\ui_artwork.c','app\ui_gesture.c','app\ui_list_window.c','app\ui_vis_eq.c','bsp\display_dma2d.c','bsp\display_touch.c','middleware\time\alarm_clock.c','middleware\ui\boot_splash.c','middleware\time\calendar_time.c','middleware\decoders\audio_format.c','middleware\ui\font_pack.c','middleware\ui\lyrics.c','middleware\storage\playlist.c','middleware\storage\persist_store.c','middleware\audio\audio_eq.c','middleware\time\sleep_timer.c','middleware\audio\spectrum.c','middleware\ui\text_encoding.c'); VendorSources = $lvgl }
    )
} elseif ($Suite -eq 'Net') {
    $tests = @(
        @{ Name = 'net-pcm-ring'; Sources = @('tests\audio\net_pcm_ring_test.c', 'middleware\audio\net_pcm_ring.c', 'middleware\decoders\decoder_sdram.c') },
        @{ Name = 'net-audio'; Sources = @('tests\net\net_audio_test.c', 'middleware\net\net_audio.c', 'middleware\net\net_core.c') },
        @{ Name = 'net-core'; Sources = @('tests\net\net_core_test.c', 'middleware\net\net_core.c') },
        @{ Name = 'net-dhcp-mdns'; Sources = @('tests\net\net_dhcp_mdns_test.c', 'middleware\net\net_dhcp.c', 'middleware\net\net_mdns.c', 'middleware\net\net_core.c') },
        @{ Name = 'net-dns'; Sources = @('tests\net\net_dns_test.c', 'middleware\net\net_dns.c', 'middleware\net\net_core.c') },
        @{ Name = 'net-sntp'; Sources = @('tests\net\net_sntp_test.c', 'middleware\net\net_sntp.c', 'middleware\net\net_dns.c', 'middleware\net\net_core.c') },
        @{ Name = 'net-tcp'; Sources = @('tests\net\net_tcp_test.c', 'middleware\net\net_tcp.c', 'middleware\net\net_core.c') },
        @{ Name = 'net-console'; Sources = @('tests\net\net_console_test.c', 'middleware\net\net_console.c', 'middleware\net\net_tcp.c', 'middleware\net\net_core.c') },
        @{ Name = 'net-ws'; Sources = @('tests\net\net_ws_test.c', 'middleware\net\net_ws.c') },
        @{ Name = 'net-http'; Sources = @('tests\net\net_http_test.c', 'middleware\net\net_http.c', 'middleware\net\net_ws.c', 'middleware\net\net_tcp.c', 'middleware\net\net_core.c') },
        @{ Name = 'net-ota'; Defines = ('/I"{0}\boot" /I"{0}\boot\shared"' -f $root); Sources = @('tests\net\net_ota_test.c', 'middleware\net\net_ota.c', 'boot\shared\sbsfu_receipt.c') },
        @{ Name = 'net-upload'; Sources = @('tests\net\net_upload_test.c', 'middleware\net\net_upload.c') },
        @{ Name = 'eth-net'; Defines = ('/DSTM32F746xx /DUSE_HAL_DRIVER /DTEST_CORE_CONTEXT=1 /DTEST_ETH_NET=1 /I"{0}\tests\fakes" /I"{0}\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc" /I"{0}\third_party\stm32cubef7\Drivers\CMSIS\Device\ST\STM32F7xx\Include"' -f $root); Sources = @('tests\net\eth_net_test.c', 'bsp\eth_net.c') },
        @{ Name = 'net-service'; Defines = ('/DTEST_NET_SERVICE=1 /I"{0}\boot" /I"{0}\boot\shared"' -f $root); Sources = @('tests\net\net_service_test.c', 'app\net_service.c', 'app\app_version.c', 'boot\shared\sbsfu_receipt.c', 'middleware\audio\audio_eq.c', 'middleware\time\alarm_clock.c', 'middleware\time\calendar_time.c', 'middleware\decoders\audio_format.c', 'middleware\audio\net_pcm_ring.c', 'middleware\net\net_core.c', 'middleware\net\net_dhcp.c', 'middleware\net\net_mdns.c', 'middleware\net\net_dns.c', 'middleware\net\net_sntp.c', 'middleware\net\net_tcp.c', 'middleware\net\net_console.c', 'middleware\net\net_http.c', 'middleware\net\net_ws.c', 'middleware\net\net_audio.c', 'middleware\net\net_radio.c', 'middleware\net\net_ota.c', 'middleware\net\net_upload.c') },
        @{ Name = 'net-radio'; Sources = @('tests\net\net_radio_test.c', 'middleware\net\net_radio.c', 'middleware\net\net_dns.c', 'middleware\net\net_tcp.c', 'middleware\net\net_core.c') }
    )
} elseif ($Suite -eq 'Evidence') {
    $tests = @(
        @{ Name = 'acceptance-fixtures'; Defines = '/DSY_HELIX_HOST_TEST=1'; Sources = @('tests\fixtures\acceptance_fixture.c','tests\fixtures\mp3_fixture.c','middleware\decoders\id3_skip.c','middleware\decoders\mp3_stream.c','middleware\helix\helix_memory.c') + $core }
    )
} else {
    $tests = $storageTests
}
if ($Case) {
    $tests = @($tests | Where-Object { $_.Name -eq $Case })
    if ($tests.Count -eq 0) { throw "Unknown $Suite test case: $Case" }
}
foreach ($test in $tests) {
    $architecture = if ($test.Architecture -eq 'x86') { 'vcvars32.bat' } else { 'vcvars64.bat' }
    $vcvars = Join-Path $installation ('VC\Auxiliary\Build\' + $architecture)
    $defines = if ($test.Defines) { $test.Defines } else { '' }
    $vendorLibrary = ''
    if ($test.VendorSources) {
        $vendorBuild = Join-Path $build 'lvgl'
        [IO.Directory]::CreateDirectory($vendorBuild) | Out-Null
        $vendorResponse = Join-Path $vendorBuild 'sources.rsp'
        $vendorSources = ($test.VendorSources | ForEach-Object { '"' + (Join-Path $root $_) + '"' }) -join ' '
        Set-Content -LiteralPath $vendorResponse -Value $vendorSources -Encoding ASCII
        $vendorLibrary = Join-Path $vendorBuild 'lvgl.lib'
        $vendorCommand = 'call "{0}" >nul && cd /d "{1}" && cl /nologo /c /std:c11 /utf-8 /W3 {2} /DLV_CONF_INCLUDE_SIMPLE /I"{3}\app" /I"{3}\bsp" /I"{3}\config" /I"{3}\middleware" /I"{3}\middleware\audio" /I"{3}\middleware\decoders" /I"{3}\middleware\storage" /I"{3}\middleware\time" /I"{3}\middleware\ui" /I"{3}\third_party\lvgl" @"{4}" && lib /nologo /OUT:"{5}" *.obj' -f $vcvars, $vendorBuild, $optimization, $root, $vendorResponse, $vendorLibrary
        & $env:ComSpec /c $vendorCommand 2>&1 | Tee-Object -FilePath (Join-Path $vendorBuild 'build.log')
        if ($LASTEXITCODE -ne 0) { throw "LVGL/$Configuration failed (exit $LASTEXITCODE)." }
    }
    $sources = ($test.Sources | ForEach-Object { '"' + (Join-Path $root $_) + '"' }) -join ' '
    if ($vendorLibrary) { $sources += ' "' + $vendorLibrary + '"' }
    if ($sources.Length -gt 4000) {
        $response = Join-Path $build ($test.Name + '.rsp')
        Set-Content -LiteralPath $response -Value $sources -Encoding ASCII
        $sources = '@"' + $response + '"'
    }
    $exe = Join-Path $build ($test.Name + '.exe')
    $linkOptions = if ($test.LinkOptions) { ' /link ' + $test.LinkOptions } else { '' }
    $command = 'call "{0}" >nul && cd /d "{1}" && cl /nologo /std:c11 /utf-8 /W4 /WX /DUNICODE /D_UNICODE {2} /I"{3}\app" /I"{3}\bsp" /I"{3}\config" /I"{3}\middleware" /I"{3}\middleware\audio" /I"{3}\middleware\decoders" /I"{3}\middleware\storage" /I"{3}\middleware\time" /I"{3}\middleware\ui" /I"{3}\tests\fixtures" /I"{3}\middleware\net" /I"{3}\middleware\fatfs" /I"{3}\third_party\sy-rtos\kernel" /I"{3}\third_party\stm32cubef7\Middlewares\Third_Party\FatFs\src" /I"{3}\third_party\helix\real" /I"{3}\third_party\helix\pub" /I"{3}\third_party\helix-aac" /I"{3}\third_party\wm8994-port" /I"{3}\third_party\stm32cubef7\Drivers\BSP\Components\Common" {6} {4} /Fe"{5}"{7} && "{5}"' -f $vcvars, $build, $optimization, $root, $sources, $exe, $defines, $linkOptions
    $log = Join-Path $build ($test.Name + '.log')
    & $env:ComSpec /c $command 2>&1 | Tee-Object -FilePath $log
    if ($LASTEXITCODE -ne 0) { throw "$Suite/$($test.Name) failed (exit $LASTEXITCODE)." }
}
if ($Suite -eq 'Decoder' -and -not $Case) {
    $reference = @(Select-String -LiteralPath (Join-Path $build 'mp3-reference.log') -Pattern '^PCM ' | ForEach-Object Line)
    $ported = @(Select-String -LiteralPath (Join-Path $build 'mp3-stream.log') -Pattern '^PCM ' | ForEach-Object Line)
    if ($reference.Count -ne 3 -or @(Compare-Object $reference $ported).Count -ne 0) {
        throw 'Ported PCM does not match the unchanged x86 reference.'
    }
    'PASS: all three PCM fingerprints match the x86 reference.'
}
if ($Suite -eq 'Evidence') {
    & python -B (Join-Path $PSScriptRoot 'tools\evidence_test.py')
    if ($LASTEXITCODE -ne 0) { throw "Evidence/Python failed (exit $LASTEXITCODE)." }
}
"PASS: $Suite/$Configuration ($($tests.Count) executables)."
