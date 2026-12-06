Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$verifierPath = Join-Path $PSScriptRoot 'verify-release-zip.ps1'
if (-not (Test-Path -LiteralPath $verifierPath -PathType Leaf)) {
    throw "Release ZIP verifier not found: $verifierPath"
}

$tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) (
    'aimtk-release-zip-tests-{0}-{1}' -f $PID, [guid]::NewGuid().ToString('N')
)
New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null

$releaseName = 'AIMtk20000101'
$sourceCab = Join-Path $tempRoot 'source-files.cab'
$sourceInstaller = Join-Path $tempRoot 'source-install.bat'
$cabBytes = [byte[]]@(0x43, 0x41, 0x42, 0x00, 0x01, 0x02, 0x03, 0xFF)
$installerBytes = [System.Text.Encoding]::ASCII.GetBytes('@echo off' + [Environment]::NewLine + 'echo test' + [Environment]::NewLine)
[System.IO.File]::WriteAllBytes($sourceCab, $cabBytes)
[System.IO.File]::WriteAllBytes($sourceInstaller, $installerBytes)

Add-Type -AssemblyName System.IO.Compression
$script:caseNumber = 0
$script:passed = 0

function New-TestZip {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path,

        [Parameter(Mandatory = $true)]
        [object[]]$Entries
    )

    $stream = [System.IO.File]::Open(
        $Path,
        [System.IO.FileMode]::CreateNew,
        [System.IO.FileAccess]::ReadWrite,
        [System.IO.FileShare]::None
    )
    $archive = $null
    try {
        $archive = [System.IO.Compression.ZipArchive]::new(
            $stream,
            [System.IO.Compression.ZipArchiveMode]::Create,
            $false
        )
        foreach ($entrySpec in $Entries) {
            $entry = $archive.CreateEntry([string]$entrySpec.Name)
            $entryStream = $entry.Open()
            try {
                [byte[]]$bytes = $entrySpec.Bytes
                $entryStream.Write($bytes, 0, $bytes.Length)
            }
            finally {
                $entryStream.Dispose()
            }
        }
    }
    finally {
        if ($null -ne $archive) {
            $archive.Dispose()
        } else {
            $stream.Dispose()
        }
    }
}

function Invoke-ValidCase {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Name,

        [Parameter(Mandatory = $true)]
        [object[]]$Entries
    )

    $script:caseNumber++
    $zipPath = Join-Path $tempRoot ('valid-{0:D2}.zip' -f $script:caseNumber)
    New-TestZip -Path $zipPath -Entries $Entries

    & $verifierPath -ZipPath $zipPath -ReleaseName $releaseName -CabPath $sourceCab -InstallerPath $sourceInstaller | Out-Null

    $script:passed++
    Write-Host "PASS: $Name"
}

function Invoke-RejectedCase {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Name,

        [Parameter(Mandatory = $true)]
        [object[]]$Entries,

        [Parameter(Mandatory = $true)]
        [string]$ExpectedError
    )

    $script:caseNumber++
    $zipPath = Join-Path $tempRoot ('invalid-{0:D2}.zip' -f $script:caseNumber)
    New-TestZip -Path $zipPath -Entries $Entries

    $rejected = $false
    $errorText = ''
    try {
        & $verifierPath -ZipPath $zipPath -ReleaseName $releaseName -CabPath $sourceCab -InstallerPath $sourceInstaller | Out-Null
    }
    catch {
        $rejected = $true
        $errorText = $_.Exception.Message
    }

    if (-not $rejected) {
        throw "Release ZIP verifier accepted invalid fixture '$Name'."
    }
    if ($errorText -notlike "*$ExpectedError*") {
        throw "Release ZIP verifier rejected '$Name' for an unexpected reason: $errorText"
    }

    $script:passed++
    Write-Host "PASS: $Name (rejected)"
}

try {
    $validEntries = @(
        @{ Name = "$releaseName/files.cab"; Bytes = $cabBytes },
        @{ Name = "$releaseName/install.bat"; Bytes = $installerBytes }
    )
    Invoke-ValidCase -Name 'valid installer ZIP' -Entries $validEntries

    $tamperedInstaller = [System.Text.Encoding]::ASCII.GetBytes('@echo off' + [Environment]::NewLine + 'echo altered' + [Environment]::NewLine)
    Invoke-RejectedCase -Name 'modified installer payload' -ExpectedError 'SHA-256 mismatch' -Entries @(
        @{ Name = "$releaseName/files.cab"; Bytes = $cabBytes },
        @{ Name = "$releaseName/install.bat"; Bytes = $tamperedInstaller }
    )

    Invoke-RejectedCase -Name 'missing installer payload' -ExpectedError 'exactly two files' -Entries @(
        @{ Name = "$releaseName/files.cab"; Bytes = $cabBytes }
    )

    Invoke-RejectedCase -Name 'unexpected extra file' -ExpectedError 'exactly two files' -Entries @(
        @{ Name = "$releaseName/files.cab"; Bytes = $cabBytes },
        @{ Name = "$releaseName/install.bat"; Bytes = $installerBytes },
        @{ Name = "$releaseName/readme.txt"; Bytes = [System.Text.Encoding]::ASCII.GetBytes('unexpected') }
    )

    Invoke-RejectedCase -Name 'duplicate file entry' -ExpectedError 'duplicate file' -Entries @(
        @{ Name = "$releaseName/files.cab"; Bytes = $cabBytes },
        @{ Name = "$releaseName/files.cab"; Bytes = $cabBytes }
    )

    Invoke-RejectedCase -Name 'unexpected release directory' -ExpectedError 'outside the expected release directory' -Entries @(
        @{ Name = 'OtherRelease/files.cab'; Bytes = $cabBytes },
        @{ Name = "$releaseName/install.bat"; Bytes = $installerBytes }
    )

    Invoke-RejectedCase -Name 'nested archive path' -ExpectedError 'unexpected nested path' -Entries @(
        @{ Name = "$releaseName/payload/files.cab"; Bytes = $cabBytes },
        @{ Name = "$releaseName/install.bat"; Bytes = $installerBytes }
    )

    Invoke-RejectedCase -Name 'backslash archive path' -ExpectedError 'noncanonical path separator' -Entries @(
        @{ Name = "$releaseName\files.cab"; Bytes = $cabBytes },
        @{ Name = "$releaseName/install.bat"; Bytes = $installerBytes }
    )

    Write-Host ("Release ZIP verifier tests passed: {0} cases." -f $script:passed)
}
finally {
    if (Test-Path -LiteralPath $tempRoot) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force
    }
}
