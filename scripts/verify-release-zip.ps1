param(
    [Parameter(Mandatory = $true)]
    [string]$ZipPath,

    [Parameter(Mandatory = $true)]
    [string]$ReleaseName,

    [Parameter(Mandatory = $true)]
    [string]$CabPath,

    [Parameter(Mandatory = $true)]
    [string]$InstallerPath
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ($ReleaseName -notmatch '^AIMtk[0-9]{8}$') {
    throw "Unexpected release directory name: $ReleaseName"
}

$resolvedZip = (Resolve-Path -LiteralPath $ZipPath).Path
$resolvedCab = (Resolve-Path -LiteralPath $CabPath).Path
$resolvedInstaller = (Resolve-Path -LiteralPath $InstallerPath).Path

Add-Type -AssemblyName System.IO.Compression
$zipStream = [System.IO.File]::OpenRead($resolvedZip)
$archive = $null
try {
    $archive = [System.IO.Compression.ZipArchive]::new(
        $zipStream,
        [System.IO.Compression.ZipArchiveMode]::Read,
        $false
    )

    $directoryEntries = @($archive.Entries | Where-Object { $_.FullName.EndsWith('/') })
    if ($directoryEntries.Count -gt 1) {
        throw "Installer ZIP contains unexpected directory entries: $($directoryEntries.FullName -join ', ')"
    }
    if ($directoryEntries.Count -eq 1 -and
        $directoryEntries[0].FullName -cne ($ReleaseName + '/')) {
        throw "Installer ZIP contains an unexpected directory entry: $($directoryEntries[0].FullName)"
    }

    $fileEntries = @($archive.Entries | Where-Object { -not $_.FullName.EndsWith('/') })
    if ($fileEntries.Count -ne 2) {
        throw "Installer ZIP must contain exactly two files (install.bat and files.cab); found $($fileEntries.Count)."
    }

    $expectedNames = @('files.cab', 'install.bat')
    $seenNames = @{}
    foreach ($entry in $fileEntries) {
        if ($entry.FullName.Contains('\')) {
            throw "Installer ZIP entry uses a noncanonical path separator: $($entry.FullName)"
        }
        $parts = $entry.FullName.Split('/')
        if ($parts.Count -eq 2) {
            if ($parts[0] -cne $ReleaseName) {
                throw "Installer ZIP entry is outside the expected release directory: $($entry.FullName)"
            }
            $entryName = $parts[1]
        } elseif ($parts.Count -eq 1) {
            $entryName = $parts[0]
        } else {
            throw "Installer ZIP entry has an unexpected nested path: $($entry.FullName)"
        }

        if ($entryName -notin $expectedNames) {
            throw "Installer ZIP contains an unexpected file: $($entry.FullName)"
        }
        if ($seenNames.ContainsKey($entryName)) {
            throw "Installer ZIP contains a duplicate file: $entryName"
        }
        $seenNames[$entryName] = $entry
    }

    foreach ($expectedName in $expectedNames) {
        if (-not $seenNames.ContainsKey($expectedName)) {
            throw "Installer ZIP is missing required file: $expectedName"
        }
    }

    $expectedSources = @{
        'files.cab' = $resolvedCab
        'install.bat' = $resolvedInstaller
    }
    foreach ($expectedName in $expectedNames) {
        $entry = $seenNames[$expectedName]
        $sourcePath = $expectedSources[$expectedName]
        $sourceInfo = Get-Item -LiteralPath $sourcePath
        if ($entry.Length -ne $sourceInfo.Length) {
            throw "Installer ZIP entry '$expectedName' has length $($entry.Length); expected $($sourceInfo.Length)."
        }

        $sourceHash = (Get-FileHash -LiteralPath $sourcePath -Algorithm SHA256).Hash
        $sha256 = [System.Security.Cryptography.SHA256]::Create()
        $entryStream = $entry.Open()
        try {
            $entryHash = [BitConverter]::ToString($sha256.ComputeHash($entryStream)).Replace('-', '')
        }
        finally {
            $entryStream.Dispose()
            $sha256.Dispose()
        }

        if ($entryHash -cne $sourceHash) {
            throw "Installer ZIP entry '$expectedName' does not match its source file (SHA-256 mismatch)."
        }
    }
}
finally {
    if ($null -ne $archive) {
        $archive.Dispose()
    } else {
        $zipStream.Dispose()
    }
}

Write-Host 'Installer ZIP integrity verified: exactly install.bat and files.cab, both matching their source files.'
