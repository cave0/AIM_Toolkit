Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$buildDir = Join-Path $repoRoot 'out\windows-x64'
$filesDir = Join-Path $repoRoot 'files'
$releaseOut = Join-Path $repoRoot 'out\release'

$executables = @(
    'AIMtk-Dlg.exe',
    'AIMtk-svc.exe',
    'aimtk-cli.exe',
    'config.exe',
    'MountImg.exe',
    'RamDiskUI.exe',
    'RamDyn.exe'
)

if (-not (Test-Path -LiteralPath $buildDir -PathType Container)) {
    throw "Build output directory not found: $buildDir"
}
if (-not (Test-Path -LiteralPath $filesDir -PathType Container)) {
    throw "Runtime dependency directory not found: $filesDir"
}

foreach ($name in $executables) {
    $source = Join-Path $buildDir $name
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
        throw "Missing built executable: $source"
    }
    Copy-Item -LiteralPath $source -Destination (Join-Path $filesDir $name) -Force
}

$required = @(
    'aim_cli.exe',
    'aim_ll.exe',
    'aimapi.dll',
    'driver\Win10\phdskmnt.cat',
    'driver\Win10\phdskmnt.inf',
    'driver\Win10\x64\phdskmnt.sys',
    'driver\Win10\x64\aimwrfltr.sys',
    'driver\Win10\x64\awealloc.sys',
    'driver\Win10\x64\deviodrv.sys',
    'driver\Win10\x64\deviosvc.exe',
    'driver\Win10\x64\VhdAccess.sys'
) + $executables | ForEach-Object { Join-Path $filesDir $_ }

foreach ($path in $required) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Missing release dependency: $path"
    }
}

$makecab = (Get-Command 'makecab.exe' -ErrorAction Stop).Source
$expand = (Get-Command 'expand.exe' -ErrorAction Stop).Source
$releaseName = 'AIMtk' + (Get-Date -Format 'yyyyMMdd')
$releaseDir = Join-Path $repoRoot $releaseName

if (Test-Path -LiteralPath $releaseDir) {
    Remove-Item -LiteralPath $releaseDir -Recurse -Force
}
New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'install.bat') -Destination $releaseDir -Force

Push-Location $repoRoot
try {
    & $makecab /d "DiskDirectoryTemplate=$releaseName" /f 'cab.txt'
    if ($LASTEXITCODE -ne 0) {
        throw "makecab failed with exit code $LASTEXITCODE."
    }
}
finally {
    Pop-Location
}

$cabPath = Join-Path $releaseDir 'files.cab'
if (-not (Test-Path -LiteralPath $cabPath -PathType Leaf)) {
    throw "makecab did not create the expected cabinet: $cabPath"
}

$cabListing = & $expand -D $cabPath 2>&1 | Out-String
if ($LASTEXITCODE -ne 0) {
    throw ("The generated cabinet failed the Expand validation:" + [Environment]::NewLine + $cabListing)
}

# expand.exe -D prints cabinet members by basename, not their stored destination paths.
# Check every expected entry so a truncated or incomplete CAB cannot pass validation.
$expectedCabMembers = @(
    'aim_cli.exe',
    'aim_ll.exe',
    'aimapi.dll',
    'AIMtk-Dlg.exe',
    'AIMtk-svc.exe',
    'aimtk-cli.exe',
    'config.exe',
    'MountImg.exe',
    'RamDiskUI.exe',
    'RamDyn.exe',
    'english.txt',
    'phdskmnt.cat',
    'phdskmnt.inf',
    'aimwrfltr.sys',
    'awealloc.sys',
    'deviodrv.sys',
    'deviosvc.exe',
    'phdskmnt.sys',
    'VhdAccess.sys'
)
foreach ($member in $expectedCabMembers) {
    $memberPattern = '(?im):\s*' + [regex]::Escape($member) + '\s*$'
    if ($cabListing -notmatch $memberPattern) {
        throw "The generated cabinet is missing expected member '$member':$([Environment]::NewLine)$cabListing"
    }
}

New-Item -ItemType Directory -Path $releaseOut -Force | Out-Null
$cabCopy = Join-Path $releaseOut 'files.cab'
Copy-Item -LiteralPath $cabPath -Destination $cabCopy -Force
$zipPath = Join-Path $releaseOut ($releaseName + '.zip')
if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}
Compress-Archive -LiteralPath $releaseDir -DestinationPath $zipPath -CompressionLevel Optimal

& (Join-Path $PSScriptRoot 'verify-release-zip.ps1') `
    -ZipPath $zipPath `
    -ReleaseName $releaseName `
    -CabPath $cabCopy `
    -InstallerPath (Join-Path $releaseDir 'install.bat')

Write-Host "Created release cabinet: $cabCopy"
Write-Host "Created installer ZIP:   $zipPath"
Write-Host ('CAB listing:' + [Environment]::NewLine + $cabListing)
