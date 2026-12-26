$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('sy-player-flash-guard-' + [guid]::NewGuid().ToString('N'))
$fixtureDirectory = Join-Path $fixture '.vscode'
$fixtureScript = Join-Path $fixtureDirectory 'flash.ps1'
[IO.Directory]::CreateDirectory($fixtureDirectory) | Out-Null
Copy-Item -LiteralPath (Join-Path $root '.vscode\flash.ps1') -Destination $fixtureScript

function Invoke-FlashFixture([string]$Arguments) {
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $start.Arguments = '-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + $fixtureScript + '" ' + $Arguments
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEnd()
        $stderr = $process.StandardError.ReadToEnd()
        $process.WaitForExit()
        return @{ ExitCode = $process.ExitCode; Output = $stdout + $stderr }
    } finally {
        $process.Dispose()
    }
}

try {
    $result = Invoke-FlashFixture ''
    if ($result.ExitCode -eq 0 -or $result.Output -notmatch 'STANDALONE_CONVERSION_REQUIRED') {
        throw "Default flashing did not refuse standalone conversion before tool checks: $($result.Output)"
    }
    'PASS: default standalone flashing is refused before tool or board access.'

    $result = Invoke-FlashFixture '-AllowStandaloneConversion -WhatIf'
    if ($result.ExitCode -ne 0 -or $result.Output -match '========== BUILD|Firmware built, flashed') {
        throw "WhatIf did not stop before build/flash: $($result.Output)"
    }
    'PASS: explicit standalone WhatIf returns without requiring tools or connecting.'

    $result = Invoke-FlashFixture '-AllowStandaloneConversion'
    if ($result.ExitCode -eq 0 -or $result.Output -notmatch 'PSInvalidOperationException,flash\.ps1' -or
        $result.Output -match '========== BUILD') {
        throw "Noninteractive standalone conversion did not require confirmation: $($result.Output)"
    }
    'PASS: opt-in alone cannot silently confirm a noninteractive conversion.'
} finally {
    Remove-Item -LiteralPath $fixtureScript -Force
    Remove-Item -LiteralPath $fixtureDirectory -Force
    Remove-Item -LiteralPath $fixture -Force
}
