[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$ArchivePath
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$pin = Get-Content -LiteralPath (Join-Path $root 'config\sbsfu-package.json') -Raw | ConvertFrom-Json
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
if ((Get-Sha256Hex $ArchivePath) -ne $pin.sha256) {
    throw 'SBSFU_PACKAGE_HASH_MISMATCH: archive does not match config\sbsfu-package.json.'
}
$cache = [IO.Path]::GetFullPath((Join-Path $root 'third_party\sbsfu\upstream'))
$prefix = $pin.archiveRoot + '/'
$destinations = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$directories = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$missing = [Collections.Generic.List[object]]::new()
$selectedCount = 0
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $ArchivePath).Path)
try {
    foreach ($required in $pin.importFiles) {
        if ($null -eq $zip.GetEntry($prefix + $required)) {
            throw "SBSFU_PACKAGE_INCOMPLETE: missing $required"
        }
    }
    foreach ($entry in $zip.Entries) {
        if (!$entry.FullName.StartsWith($prefix, [StringComparison]::Ordinal) -or
            $entry.FullName.EndsWith('/')) {
            continue
        }
        $relative = $entry.FullName.Substring($prefix.Length)
        $selected = $pin.importFiles -ccontains $relative
        foreach ($tree in $pin.importDirectories) {
            if ($relative.StartsWith($tree, [StringComparison]::Ordinal)) { $selected = $true; break }
        }
        if (!$selected -or $relative -match '\.(exe|dll|pyd|pyc|pyo|out|o|bin|hex|sfb|elf|a|lib)$') {
            continue
        }
        if ($relative -match '(^|[\\/])\.\.?([\\/]|$)|:' -or
            [IO.Path]::IsPathRooted($relative)) {
            throw "SBSFU_UNSAFE_ARCHIVE_PATH: $relative"
        }
        $destination = [IO.Path]::GetFullPath((Join-Path $cache $relative.Replace('/', '\')))
        if (!$destination.StartsWith($cache + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw "SBSFU_UNSAFE_ARCHIVE_PATH: $relative"
        }
        if (!$destinations.Add($destination)) {
            throw "SBSFU_DUPLICATE_ARCHIVE_PATH: $relative"
        }
        $parent = Split-Path -Parent $destination
        while ($parent -eq $cache -or $parent.StartsWith($cache + '\', [StringComparison]::OrdinalIgnoreCase)) {
            if (!$directories.Add($parent)) { break }
            if (Test-Path -LiteralPath $parent) {
                $item = Get-Item -LiteralPath $parent
                if (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                    throw "SBSFU_CACHE_MODIFIED: unexpected destination directory $parent"
                }
            }
            $parent = Split-Path -Parent $parent
        }
        if (Test-Path -LiteralPath $destination) {
            $item = Get-Item -LiteralPath $destination
            if ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw "SBSFU_CACHE_MODIFIED: unexpected destination file $relative"
            }
            $stream = $entry.Open()
            $sha = [Security.Cryptography.SHA256]::Create()
            try {
                $expected = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '')
            } finally {
                $sha.Dispose()
                $stream.Dispose()
            }
            if ((Get-Sha256Hex $destination) -ne $expected) {
                throw "SBSFU_CACHE_MODIFIED: $relative differs from the pinned archive; not overwritten."
            }
        } else {
            $missing.Add([pscustomobject]@{ Entry = $entry; Destination = $destination })
        }
        $selectedCount++
    }
    if ($selectedCount -eq 0) { throw 'SBSFU_PACKAGE_INCOMPLETE: no selected source files.' }
    foreach ($file in $missing) {
        [IO.Directory]::CreateDirectory((Split-Path -Parent $file.Destination)) | Out-Null
        [IO.Compression.ZipFileExtensions]::ExtractToFile($file.Entry, $file.Destination, $false)
    }
} finally {
    $zip.Dispose()
}
"PASS: $($pin.package) $($pin.version), $selectedCount selected files verified, $($missing.Count) imported."
"Source cache: $cache"
"Package SHA-256: $($pin.sha256)"
