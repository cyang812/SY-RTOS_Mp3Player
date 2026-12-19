[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'High')]
param(
    [switch]$AllowStandaloneConversion
)
$ErrorActionPreference = "Stop"

if (!$AllowStandaloneConversion) {
    throw "STANDALONE_CONVERSION_REQUIRED: This standalone image can overwrite SE/SBSFU. No board access was attempted. Use -AllowStandaloneConversion only for an explicitly approved standalone conversion; add -WhatIf for a preview."
}
if (!$PSCmdlet.ShouldProcess("STM32F746G-Discovery internal flash",
                            "Convert to standalone Debug firmware (may overwrite SE/SBSFU), program, verify and reset")) {
    return
}

# Tool paths
$IarBuild = "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe"

$Programmer = "C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe"

# Project paths
$RepositoryRoot = Split-Path -Parent $PSScriptRoot
$Configuration = "Debug"
$Project = Join-Path $RepositoryRoot "iar\SY-RTOS-MP3Player.ewp"
$Output = Join-Path $RepositoryRoot "iar\$Configuration\Exe\SY-RTOS-MP3Player.out"

# Check tools and files
foreach ($path in @($IarBuild, $Programmer, $Project)) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
        Write-Error "File not found: $path"
        exit 1
    }
}

Write-Host "`n========== BUILD ==========" -ForegroundColor Cyan

& $IarBuild $Project -make $Configuration

if ($LASTEXITCODE -ne 0) {
    Write-Error "Build failed. Flash aborted."
    exit $LASTEXITCODE
}

if (!(Test-Path -LiteralPath $Output -PathType Leaf)) {
    Write-Error "Firmware output not found: $Output"
    exit 1
}

Write-Host "`n========== FLASH + VERIFY + RESET ==========" -ForegroundColor Cyan

& $Programmer -c port=SWD -w $Output -v -rst

if ($LASTEXITCODE -ne 0) {
    Write-Error "Flash failed."
    exit $LASTEXITCODE
}

Write-Host "`n========== SUCCESS ==========" -ForegroundColor Green
Write-Host "Firmware built, flashed, verified and reset."
