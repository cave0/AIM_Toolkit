param(
    [Parameter(Mandatory = $true)]
    [string]$CliPath
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$PSNativeCommandUseErrorActionPreference = $false

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ([System.IO.Path]::IsPathRooted($CliPath)) {
    $resolvedCli = (Resolve-Path -LiteralPath $CliPath).Path
} else {
    $resolvedCli = (Resolve-Path -LiteralPath (Join-Path $repoRoot $CliPath)).Path
}
if (-not (Test-Path -LiteralPath $resolvedCli -PathType Leaf)) {
    throw "CLI executable not found: $resolvedCli"
}

$utf8NoBom = [System.Text.UTF8Encoding]::new($false)
$utf8WithBom = [System.Text.UTF8Encoding]::new($true)
$tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) (
    'aimtk-cli-validation-{0}-{1}' -f $PID, [guid]::NewGuid().ToString('N')
)
New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null
$script:caseNumber = 0
$script:passed = 0

function New-ConfigJson {
    param([hashtable]$Defaults)

    $document = [ordered]@{
        format = 'AIMToolkitConfig'
        version = 1
        defaults = $Defaults
        profiles = @()
    }
    return ConvertTo-Json -InputObject $document -Depth 8 -Compress
}

function Invoke-NumberValueCase {
    param(
        [string]$Name,
        [string]$Field,
        [ulong]$Value,
        [bool]$ShouldPass
    )
    $content = New-ConfigJson -Defaults @{ $Field = $Value }
    Invoke-ValidationCase -Name $Name -ShouldPass $ShouldPass -Content $content
}

function Invoke-StringLengthCase {
    param(
        [string]$Name,
        [string]$Field,
        [int]$Length,
        [bool]$ShouldPass
    )
    $value = 'X' * $Length
    $content = New-ConfigJson -Defaults @{ $Field = $value }
    Invoke-ValidationCase -Name $Name -ShouldPass $ShouldPass -Content $content
}

function Invoke-ValidationCase {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Name,
        [Parameter(Mandatory = $true)]
        [bool]$ShouldPass,
        [string]$Content,
        [byte[]]$Bytes
    )

    $script:caseNumber++
    $casePath = Join-Path $tempRoot ('case-{0:D2}.json' -f $script:caseNumber)
    if ($PSBoundParameters.ContainsKey('Bytes')) {
        [System.IO.File]::WriteAllBytes($casePath, $Bytes)
    } else {
        [System.IO.File]::WriteAllText($casePath, $Content, $utf8NoBom)
    }

    $output = & $resolvedCli validate $casePath 2>&1
    $exitCode = $LASTEXITCODE
    $global:LASTEXITCODE = 0
    $actualPass = ($exitCode -eq 0)
    if ($actualPass -ne $ShouldPass) {
        $details = ($output | ForEach-Object { $_.ToString() }) -join [Environment]::NewLine
        throw ("CLI validation case '{0}' returned exit code {1}; expected success={2}.{3}{4}" -f $Name, $exitCode, $ShouldPass, [Environment]::NewLine, $details)
    }

    $script:passed++
    Write-Host ("PASS: {0} (exit {1})" -f $Name, $exitCode)
}

function Invoke-ValidationJsonCase {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Name,
        [Parameter(Mandatory = $true)]
        [string]$Content,
        [Parameter(Mandatory = $true)]
        [bool]$ExpectedValid,
        [int]$ExpectedDefaultSettings = 0,
        [int]$ExpectedProfiles = 0,
        [string]$ExpectedDiagnostic
    )

    $script:caseNumber++
    $casePath = Join-Path $tempRoot ('json-case-{0:D2}.json' -f $script:caseNumber)
    $stderrPath = Join-Path $tempRoot ('json-case-{0:D2}.stderr' -f $script:caseNumber)
    [System.IO.File]::WriteAllText($casePath, $Content, $utf8NoBom)

    $output = & $resolvedCli validate $casePath --json 2> $stderrPath
    $exitCode = $LASTEXITCODE
    $global:LASTEXITCODE = 0
    $stdoutLines = @($output | ForEach-Object { $_.ToString() })
    if ($stdoutLines.Count -ne 1 -or [string]::IsNullOrWhiteSpace($stdoutLines[0])) {
        $details = $stdoutLines -join [Environment]::NewLine
        throw ("CLI JSON validation case '{0}' must emit exactly one non-empty stdout line; got: {1}" -f $Name, $details)
    }
    $stdoutText = $stdoutLines[0]
    $stderrText = [System.IO.File]::ReadAllText($stderrPath)
    try {
        $result = ConvertFrom-Json -InputObject $stdoutText -ErrorAction Stop
    } catch {
        throw ("CLI JSON validation case '{0}' did not emit valid JSON on stdout: {1}" -f $Name, $stdoutText)
    }

    if ([bool]$result.valid -ne $ExpectedValid) {
        throw ("CLI JSON validation case '{0}' returned valid={1}; expected {2}." -f $Name, $result.valid, $ExpectedValid)
    }

    $actualProperties = @($result.PSObject.Properties.Name | Sort-Object)
    if ($ExpectedValid) {
        $expectedProperties = @('defaultSettings', 'profiles', 'valid')
    } else {
        $expectedProperties = @('valid')
    }
    if (($actualProperties -join ',') -cne ($expectedProperties -join ',')) {
        throw ("CLI JSON validation case '{0}' returned unexpected properties: {1}" -f $Name, ($actualProperties -join ','))
    }

    if ($ExpectedValid) {
        if ($exitCode -ne 0 -or
            [int]$result.defaultSettings -ne $ExpectedDefaultSettings -or
            [int]$result.profiles -ne $ExpectedProfiles) {
            throw ("CLI JSON validation success summary was incorrect: exit={0}, stdout={1}" -f $exitCode, $stdoutText)
        }
        if ($stderrText.Length -ne 0) {
            throw ("CLI JSON validation success unexpectedly wrote to stderr: {0}" -f $stderrText)
        }
    } else {
        if ($exitCode -ne 1 -or [string]::IsNullOrWhiteSpace($ExpectedDiagnostic) -or
            $stderrText -notlike "*$ExpectedDiagnostic*") {
            throw ("CLI JSON validation failure did not preserve its expected diagnostic on stderr: exit={0}, stderr={1}" -f $exitCode, $stderrText)
        }
    }

    $script:passed++
    Write-Host ("PASS: {0} (exit {1})" -f $Name, $exitCode)
}

try {
    $examplePath = Join-Path $repoRoot 'examples/aimtk-config.example.json'
    $exampleText = [System.IO.File]::ReadAllText($examplePath, $utf8NoBom)
    Invoke-ValidationCase -Name 'repository example' -ShouldPass $true -Content $exampleText

    $valid = '{"format":"AIMToolkitConfig","version":1,"defaults":{"WantedDrive":"R","DriveSize":64,"Unit":1,"Label":"RamDisk"},"profiles":[]}'
    Invoke-ValidationCase -Name 'minimal valid defaults' -ShouldPass $true -Content $valid

    $validProfile = '{"format":"AIMToolkitConfig","version":1,"defaults":{},"profiles":[{"slot":"0","settings":{"RDMountPoint":"C:\\RamDisks\\Work","SyncFlags":1}}]}'
    Invoke-ValidationCase -Name 'folder-mount profile' -ShouldPass $true -Content $validProfile

    $unicode = $valid.Replace('"Label":"RamDisk"', '"Label":"AIM 🚀"')
    Invoke-ValidationCase -Name 'UTF-8 supplementary Unicode' -ShouldPass $true -Content $unicode

    $escapedPair = $valid.Replace('"Label":"RamDisk"', '"Label":"\uD83D\uDE80"')
    Invoke-ValidationCase -Name 'escaped Unicode surrogate pair' -ShouldPass $true -Content $escapedPair

    $lowerBoundaries = New-ConfigJson -Defaults @{
        WantedDrive = 'A'; DriveSize = 1; Unit = 0; Cluster = 0; BlockSize = 12
        DynMethod = 0; Awealloc = 0; Dynamic = 0; WinBoot = 0; TempFolder = 0
        QuickFormat = 0; Removable = 0; SectorSize = 512; FileSystem = 0
        NumaNode = 0; SyncInterval = 0
    }
    Invoke-ValidationCase -Name 'all numeric lower boundaries' -ShouldPass $true -Content $lowerBoundaries

    $upperBoundaries = New-ConfigJson -Defaults @{
        WantedDrive = 'Z'; DriveSize = 4294967295; Unit = 2; Cluster = 8; BlockSize = 30
        DynMethod = 2; Awealloc = 2; Dynamic = 1; WinBoot = 1; TempFolder = 1
        QuickFormat = 1; Removable = 1; SectorSize = 4096; FileSystem = 259
        NumaNode = 65535; SyncInterval = 60
    }
    Invoke-ValidationCase -Name 'all numeric upper boundaries' -ShouldPass $true -Content $upperBoundaries

    foreach ($fileSystem in 0..3) {
        foreach ($compression in 0..1) {
            $value = [ulong]($fileSystem + ($compression * 256))
            Invoke-NumberValueCase -Name ("file-system value {0}" -f $value) -Field 'FileSystem' -Value $value -ShouldPass $true
        }
    }

    foreach ($numaSentinel in @([ulong]4294967295, [ulong]4294967294)) {
        Invoke-NumberValueCase -Name ("NUMA sentinel {0}" -f $numaSentinel) -Field 'NumaNode' -Value $numaSentinel -ShouldPass $true
    }

    Invoke-NumberValueCase -Name 'SyncFlags empty mask' -Field 'SyncFlags' -Value 0 -ShouldPass $true

    Invoke-NumberValueCase -Name 'SyncFlags all assigned bits' -Field 'SyncFlags' -Value 31 -ShouldPass $true

    foreach ($interval in @(0, 5, 15, 30, 60)) {
        Invoke-NumberValueCase -Name ("sync interval {0}" -f $interval) -Field 'SyncInterval' -Value $interval -ShouldPass $true
    }

    foreach ($case in @(
        @{ Name = 'invalid Unit=3'; Field = 'Unit'; Value = 3 },
        @{ Name = 'invalid Cluster=9'; Field = 'Cluster'; Value = 9 },
        @{ Name = 'invalid BlockSize=11'; Field = 'BlockSize'; Value = 11 },
        @{ Name = 'invalid BlockSize=31'; Field = 'BlockSize'; Value = 31 },
        @{ Name = 'invalid DynMethod=3'; Field = 'DynMethod'; Value = 3 },
        @{ Name = 'invalid Awealloc=3'; Field = 'Awealloc'; Value = 3 },
        @{ Name = 'invalid Dynamic=2'; Field = 'Dynamic'; Value = 2 },
        @{ Name = 'invalid FileSystem=4'; Field = 'FileSystem'; Value = 4 },
        @{ Name = 'invalid FileSystem=512'; Field = 'FileSystem'; Value = 512 },
        @{ Name = 'invalid SectorSize=1024'; Field = 'SectorSize'; Value = 1024 },
        @{ Name = 'invalid NumaNode=65536'; Field = 'NumaNode'; Value = 65536 },
        @{ Name = 'invalid SyncFlags unknown bit'; Field = 'SyncFlags'; Value = 32 },
                @{ Name = 'invalid SyncFlags high bits'; Field = 'SyncFlags'; Value = 4294967295 },
                @{ Name = 'invalid SyncInterval=10'; Field = 'SyncInterval'; Value = 10 }
    )) {
        Invoke-NumberValueCase -Name $case.Name -Field $case.Field -Value ([ulong]$case.Value) -ShouldPass $false
    }

    Invoke-StringLengthCase -Name 'maximum Label length' -Field 'Label' -Length 32 -ShouldPass $true
    Invoke-StringLengthCase -Name 'Label over limit' -Field 'Label' -Length 33 -ShouldPass $false
    Invoke-StringLengthCase -Name 'maximum SyncExcluded length' -Field 'SyncExcluded' -Length 499 -ShouldPass $true
    Invoke-StringLengthCase -Name 'SyncExcluded over limit' -Field 'SyncExcluded' -Length 500 -ShouldPass $false
    Invoke-StringLengthCase -Name 'maximum RDMountPoint length' -Field 'RDMountPoint' -Length 259 -ShouldPass $true
    Invoke-StringLengthCase -Name 'RDMountPoint over limit' -Field 'RDMountPoint' -Length 260 -ShouldPass $false
    Invoke-StringLengthCase -Name 'maximum ImageFile length' -Field 'ImageFile' -Length 260 -ShouldPass $true
    Invoke-StringLengthCase -Name 'ImageFile over limit' -Field 'ImageFile' -Length 261 -ShouldPass $false
    $customFolders = "Temp\User`r`nAppDataLocal_Redirects\Microsoft\EdgeCache`r`nGBE\backup`r`nAppDataLocal_Redirects\.Icecream Ebook Reader\Bookshelf"
    Invoke-ValidationCase -Name 'custom AutoFolders list' -ShouldPass $true -Content (New-ConfigJson -Defaults @{ AutoFolders = $customFolders })
    Invoke-ValidationCase -Name 'empty AutoFolders list' -ShouldPass $true -Content (New-ConfigJson -Defaults @{ AutoFolders = '' })
    Invoke-ValidationCase -Name 'AutoFolders rejects parent traversal' -ShouldPass $false -Content (New-ConfigJson -Defaults @{ AutoFolders = "Temp\..\outside" })
    Invoke-ValidationCase -Name 'AutoFolders rejects rooted path' -ShouldPass $false -Content (New-ConfigJson -Defaults @{ AutoFolders = "C:\outside" })
    Invoke-ValidationCase -Name 'AutoFolders rejects drive-relative path' -ShouldPass $false -Content (New-ConfigJson -Defaults @{ AutoFolders = "C:outside" })
    Invoke-ValidationCase -Name 'AutoFolders rejects reserved device name' -ShouldPass $false -Content (New-ConfigJson -Defaults @{ AutoFolders = "Temp\CON\Cache" })
    Invoke-ValidationCase -Name 'AutoFolders rejects trailing dot' -ShouldPass $false -Content (New-ConfigJson -Defaults @{ AutoFolders = "Temp\Cache." })

    Invoke-StringLengthCase -Name 'maximum RunObject length' -Field 'RunObject' -Length 259 -ShouldPass $true
    Invoke-StringLengthCase -Name 'RunObject over limit' -Field 'RunObject' -Length 260 -ShouldPass $false

    $bomBytes = $utf8WithBom.GetPreamble() + $utf8NoBom.GetBytes($valid)
    Invoke-ValidationCase -Name 'UTF-8 BOM input' -ShouldPass $true -Bytes $bomBytes

    Invoke-ValidationCase -Name 'malformed JSON' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":64,},"profiles":[]}'
    Invoke-ValidationCase -Name 'duplicate setting property' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":64,"DriveSize":32},"profiles":[]}'
    Invoke-ValidationCase -Name 'unknown root property' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":64},"profiles":[],"extra":true}'
    Invoke-ValidationCase -Name 'unsupported format version' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":2,"defaults":{"DriveSize":64},"profiles":[]}'
    Invoke-ValidationCase -Name 'numeric range violation' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":0},"profiles":[]}'
    Invoke-ValidationCase -Name 'uint32 overflow' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":4294967296},"profiles":[]}'
    Invoke-ValidationCase -Name 'wrong setting type' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":"64"},"profiles":[]}'
    Invoke-ValidationCase -Name 'leading zero integer rejected' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":01},"profiles":[]}'
    Invoke-ValidationCase -Name 'negative integer rejected' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":-1},"profiles":[]}'
    Invoke-ValidationCase -Name 'fractional setting value rejected' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":1.5},"profiles":[]}'
    Invoke-ValidationCase -Name 'boolean setting value rejected' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":true},"profiles":[]}'
    Invoke-ValidationCase -Name 'WantedDrive lowercase rejected' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"WantedDrive":"r"},"profiles":[]}'
    Invoke-ValidationCase -Name 'profile-only field restriction' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{},"profiles":[{"slot":"R","settings":{"WantedDrive":"R"}}]}'
    Invoke-ValidationCase -Name 'duplicate profile slot' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{},"profiles":[{"slot":"R","settings":{"DriveSize":64}},{"slot":"R","settings":{"DriveSize":32}}]}'
    Invoke-ValidationCase -Name 'unpaired Unicode surrogate' -ShouldPass $false -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"Label":"\uD800"},"profiles":[]}'

    $invalidUtf8 = [byte[]]@(0x7B, 0x22, 0x66, 0x6F, 0x72, 0x6D, 0x61, 0x74, 0x22, 0x3A, 0xFF, 0x7D)
    Invoke-ValidationCase -Name 'invalid UTF-8 bytes' -ShouldPass $false -Bytes $invalidUtf8

    $tooDeep = ('[' * 70) + '0' + (']' * 70)
    Invoke-ValidationCase -Name 'JSON nesting limit' -ShouldPass $false -Content $tooDeep

    $tooManyTokens = '{"x":[' + (('0,' * 32770)) + '0]}'
    Invoke-ValidationCase -Name 'JSON token limit' -ShouldPass $false -Content $tooManyTokens

    $tooLarge = $valid + (' ' * (1024 * 1024 + 1))
    Invoke-ValidationCase -Name 'one-megabyte input limit' -ShouldPass $false -Content $tooLarge

    Invoke-ValidationJsonCase -Name 'JSON validation success' -Content $valid -ExpectedValid $true -ExpectedDefaultSettings 4 -ExpectedProfiles 0
    $profileOnly = '{"format":"AIMToolkitConfig","version":1,"defaults":{},"profiles":[{"slot":"R","settings":{"DriveSize":64}}]}'
    Invoke-ValidationJsonCase -Name 'JSON validation profile-only success' -Content $profileOnly -ExpectedValid $true -ExpectedDefaultSettings 0 -ExpectedProfiles 1
    Invoke-ValidationJsonCase -Name 'JSON validation failure' -Content '{"format":"AIMToolkitConfig","version":1,"defaults":{"DriveSize":0},"profiles":[]}' -ExpectedValid $false -ExpectedDiagnostic "Field 'DriveSize' has an out-of-range value."

    Write-Host ("CLI configuration validation passed: {0} cases." -f $script:passed)
}
finally {
    if (Test-Path -LiteralPath $tempRoot) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force
    }
}
