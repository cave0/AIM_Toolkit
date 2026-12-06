Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$verifierPath = Join-Path $PSScriptRoot 'verify-cab-members.ps1'
if (-not (Test-Path -LiteralPath $verifierPath -PathType Leaf)) {
    throw "CAB member verifier not found: $verifierPath"
}

$expected = @('aim_cli.exe', 'aimapi.dll', 'config.exe', 'phdskmnt.sys')
$validListing = @'
Microsoft (R) File Expansion Utility
D:\release\files.cab: aim_cli.exe
D:\release\files.cab: aimapi.dll
D:\release\files.cab: config.exe
D:\release\files.cab: phdskmnt.sys
4 files total.
'@

$script:passed = 0

function Invoke-ValidCase {
    param([string]$Name, [string]$Listing)

    & $verifierPath -CabListing $Listing -ExpectedMembers $expected | Out-Null
    $script:passed++
    Write-Host "PASS: $Name"
}

function Invoke-RejectedCase {
    param(
        [string]$Name,
        [string]$Listing,
        [string]$ExpectedError
    )

    $rejected = $false
    $errorText = ''
    try {
        & $verifierPath -CabListing $Listing -ExpectedMembers $expected | Out-Null
    }
    catch {
        $rejected = $true
        $errorText = $_.Exception.Message
    }

    if (-not $rejected) {
        throw "CAB member verifier accepted invalid listing '$Name'."
    }
    if ($errorText -notlike "*$ExpectedError*") {
        throw "CAB member verifier rejected '$Name' for an unexpected reason: $errorText"
    }

    $script:passed++
    Write-Host "PASS: $Name (rejected)"
}

Invoke-ValidCase -Name 'exact CAB member set' -Listing $validListing

Invoke-RejectedCase -Name 'missing member' -ExpectedError 'missing:' -Listing @'
D:\release\files.cab: aim_cli.exe
D:\release\files.cab: aimapi.dll
D:\release\files.cab: config.exe
3 files total.
'@

Invoke-RejectedCase -Name 'unexpected extra member' -ExpectedError 'unexpected:' -Listing @'
D:\release\files.cab: aim_cli.exe
D:\release\files.cab: aimapi.dll
D:\release\files.cab: config.exe
D:\release\files.cab: phdskmnt.sys
D:\release\files.cab: surprise.dll
5 files total.
'@

Invoke-RejectedCase -Name 'duplicate member' -ExpectedError 'duplicate members' -Listing @'
D:\release\files.cab: aim_cli.exe
D:\release\files.cab: aimapi.dll
D:\release\files.cab: config.exe
D:\release\files.cab: phdskmnt.sys
D:\release\files.cab: AIM_CLI.EXE
5 files total.
'@

Invoke-RejectedCase -Name 'unrecognized listing' -ExpectedError 'no recognizable CAB members' -Listing @'
Microsoft (R) File Expansion Utility
4 files total.
'@

Write-Host ("CAB member verifier tests passed: {0} cases." -f $script:passed)
