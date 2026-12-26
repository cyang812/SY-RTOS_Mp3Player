$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$importer = Join-Path $root 'tools\sbsfu\import-package.ps1'
if (!(Test-Path -LiteralPath $importer -PathType Leaf)) {
    throw 'SBSFU package importer is not implemented.'
}
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('sy-sbsfu-package-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($fixture) | Out-Null

function New-PackageFixture([string]$Name, [bool]$Traversal = $false, [bool]$Duplicate = $false) {
    $workspace = Join-Path $fixture $Name
    $tools = Join-Path $workspace 'tools\sbsfu'
    $config = Join-Path $workspace 'config'
    [IO.Directory]::CreateDirectory($tools) | Out-Null
    [IO.Directory]::CreateDirectory($config) | Out-Null
    Copy-Item -LiteralPath $importer -Destination (Join-Path $tools 'import-package.ps1')
    $archive = Join-Path $workspace 'official.zip'
    $zip = [IO.Compression.ZipFile]::Open($archive, [IO.Compression.ZipArchiveMode]::Create)
    try {
        $entries = [ordered]@{
            'SBSFU_TEST/Package_license.md' = 'fixture license'
            'SBSFU_TEST/Sources/boot.c' = 'fixture source'
            'SBSFU_TEST/Sources/tool.exe' = 'must not be extracted or executed'
            'SBSFU_TEST/Unselected/unrelated.txt' = 'not a selected component'
        }
        if ($Traversal) { $entries['SBSFU_TEST/Sources/../../escape.txt'] = 'escape' }
        foreach ($name in $entries.Keys) {
            $entry = $zip.CreateEntry($name)
            $writer = [IO.StreamWriter]::new($entry.Open())
            try { $writer.Write($entries[$name]) } finally { $writer.Dispose() }
        }
        if ($Duplicate) {
            $entry = $zip.CreateEntry('SBSFU_TEST/Sources/BOOT.c')
            $writer = [IO.StreamWriter]::new($entry.Open())
            try { $writer.Write('case-colliding source') } finally { $writer.Dispose() }
        }
    } finally {
        $zip.Dispose()
    }
    $pin = @{
        package = 'SBSFU_TEST'; version = 'test'
        archiveRoot = 'SBSFU_TEST'
        sha256 = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash
        importFiles = @('Package_license.md')
        importDirectories = @('Sources/')
    }
    $pin | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $config 'sbsfu-package.json') -Encoding ASCII
    return $workspace
}

function Assert-ImportFails([string]$Workspace, [string]$Code) {
    try {
        & (Join-Path $Workspace 'tools\sbsfu\import-package.ps1') -ArchivePath (Join-Path $Workspace 'official.zip')
    } catch {
        if ($_.Exception.Message -notmatch $Code) { throw }
        return
    }
    throw "Expected import rejection: $Code"
}

try {
    $workspace = New-PackageFixture 'wrong-hash'
    [IO.File]::AppendAllText((Join-Path $workspace 'official.zip'), 'tampered')
    Assert-ImportFails $workspace 'SBSFU_PACKAGE_HASH_MISMATCH'
    if (Test-Path -LiteralPath (Join-Path $workspace 'third_party')) {
        throw 'A rejected archive created destination files.'
    }
    'PASS: wrong archive hash is rejected before extraction.'

    $workspace = New-PackageFixture 'valid'
    $command = Join-Path $workspace 'tools\sbsfu\import-package.ps1'
    & $command -ArchivePath (Join-Path $workspace 'official.zip')
    $cache = Join-Path $workspace 'third_party\sbsfu\upstream'
    $source = Join-Path $cache 'Sources\boot.c'
    if ((Get-Content -LiteralPath $source -Raw) -ne 'fixture source' -or
        (Get-Content -LiteralPath (Join-Path $cache 'Package_license.md') -Raw) -ne 'fixture license' -or
        (Test-Path -LiteralPath (Join-Path $cache 'Sources\tool.exe')) -or
        (Test-Path -LiteralPath (Join-Path $cache 'Unselected'))) {
        throw 'Import did not retain only the selected source and license.'
    }
    $before = (Get-Item -LiteralPath $source).LastWriteTimeUtc
    & $command -ArchivePath (Join-Path $workspace 'official.zip')
    if ((Get-Item -LiteralPath $source).LastWriteTimeUtc -ne $before) {
        throw 'Repeated verified import rewrote an existing source file.'
    }
    'PASS: selected source/licenses are imported and matching cache is reused unchanged.'

    [IO.File]::WriteAllText($source, 'local change')
    Assert-ImportFails $workspace 'SBSFU_CACHE_MODIFIED'
    if ((Get-Content -LiteralPath $source -Raw) -ne 'local change') {
        throw 'A local source modification was overwritten.'
    }
    'PASS: modified cached source is rejected, not silently overwritten.'

    $workspace = New-PackageFixture 'traversal' $true
    Assert-ImportFails $workspace 'SBSFU_UNSAFE_ARCHIVE_PATH'
    if ((Test-Path -LiteralPath (Join-Path $workspace 'third_party')) -or
        (Test-Path -LiteralPath (Join-Path $workspace 'escape.txt'))) {
        throw 'An unsafe archive changed the destination.'
    }
    'PASS: traversal is rejected before any destination write.'

    $workspace = New-PackageFixture 'duplicate' $false $true
    Assert-ImportFails $workspace 'SBSFU_DUPLICATE_ARCHIVE_PATH'
    if (Test-Path -LiteralPath (Join-Path $workspace 'third_party')) {
        throw 'A duplicate archive changed the destination.'
    }
    'PASS: Windows case-colliding paths are rejected before extraction.'
} finally {
    [IO.Directory]::Delete($fixture, $true)
}
