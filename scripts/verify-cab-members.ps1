param(
    [Parameter(Mandatory = $true)]
    [string]$CabListing,

    [Parameter(Mandatory = $true)]
    [string[]]$ExpectedMembers
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ($ExpectedMembers.Count -eq 0) {
    throw 'The expected CAB member list must not be empty.'
}

$expectedDuplicates = @(
    $ExpectedMembers |
        Group-Object { $_.ToLowerInvariant() } |
        Where-Object { $_.Count -gt 1 }
)
if ($expectedDuplicates.Count -gt 0) {
    throw "The expected CAB member list contains duplicate names: $(($expectedDuplicates | ForEach-Object Name) -join ', ')."
}

$listingMatches = [regex]::Matches(
    $CabListing,
    '(?im)^.*\.cab:\s*(?<name>[^:\r\n]+)\s*$'
)
$actualMembers = @(
    $listingMatches |
        ForEach-Object { $_.Groups['name'].Value.Trim() } |
        Where-Object { $_.Length -gt 0 }
)

if ($actualMembers.Count -eq 0) {
    throw 'The cabinet listing contains no recognizable CAB members.'
}

$duplicates = @(
    $actualMembers |
        Group-Object { $_.ToLowerInvariant() } |
        Where-Object { $_.Count -gt 1 }
)
if ($duplicates.Count -gt 0) {
    throw "The generated cabinet contains duplicate members: $(($duplicates | ForEach-Object Name) -join ', ')."
}

$missing = @($ExpectedMembers | Where-Object { $_ -notin $actualMembers })
$unexpected = @($actualMembers | Where-Object { $_ -notin $ExpectedMembers })

if ($missing.Count -gt 0 -or $unexpected.Count -gt 0) {
    $details = @()
    if ($missing.Count -gt 0) {
        $details += "missing: $($missing -join ', ')"
    }
    if ($unexpected.Count -gt 0) {
        $details += "unexpected: $($unexpected -join ', ')"
    }
    throw "The generated cabinet does not match the exact expected member set ($($details -join '; '))."
}

if ($actualMembers.Count -ne $ExpectedMembers.Count) {
    throw "The generated cabinet contains $($actualMembers.Count) entries; expected exactly $($ExpectedMembers.Count)."
}

Write-Host "CAB member set verified: exactly $($actualMembers.Count) expected members, with no duplicates or extras."
