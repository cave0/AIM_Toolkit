Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$driverRoot = Join-Path $repoRoot 'files\driver\Win10'
$catalog = Join-Path $driverRoot 'phdskmnt.cat'
$inf = Join-Path $driverRoot 'phdskmnt.inf'
$x64 = Join-Path $driverRoot 'x64'

$required = @(
    $catalog,
    $inf,
    (Join-Path $x64 'phdskmnt.sys'),
    (Join-Path $x64 'aimwrfltr.sys'),
    (Join-Path $x64 'awealloc.sys'),
    (Join-Path $x64 'deviodrv.sys'),
    (Join-Path $x64 'deviosvc.exe'),
    (Join-Path $x64 'VhdAccess.sys')
)
foreach ($path in $required) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Required Win10 x64 driver package file is missing: $path"
    }
}

$infText = Get-Content -LiteralPath $inf -Raw
if ($infText -notmatch '(?im)^CatalogFile\s*=\s*phdskmnt\.cat\s*$') {
    throw 'The INF does not refer to the expected phdskmnt.cat catalog.'
}
if ($infText -notmatch '(?im)^DriverVer\s*=\s*11/30/2026,5\.39\.54\.377\s*$') {
    Write-Warning 'The INF DriverVer differs from the version observed during repository inspection.'
}

$programFilesX86 = (Get-Item -Path 'Env:ProgramFiles(x86)' -ErrorAction SilentlyContinue).Value
$signtoolCandidates = @()
if ($programFilesX86) {
    $kitsRoot = Join-Path $programFilesX86 'Windows Kits\10\bin'
    if (Test-Path -LiteralPath $kitsRoot) {
        $signtoolCandidates = @(Get-ChildItem -Path (Join-Path $kitsRoot '*\x64\signtool.exe') -File -ErrorAction SilentlyContinue)
    }
}
if ($signtoolCandidates.Count -gt 0) {
    $signtool = ($signtoolCandidates | Sort-Object FullName -Descending | Select-Object -First 1).FullName
} else {
    $command = Get-Command 'signtool.exe' -ErrorAction SilentlyContinue
    if ($null -eq $command) {
        throw 'Windows SDK SignTool was not found on this runner.'
    }
    $signtool = $command.Source
}

Write-Host "SignTool: $signtool"
Write-Host 'Verifying catalog signature using kernel-mode policy...'
& $signtool verify /kp /v $catalog
if ($LASTEXITCODE -ne 0) {
    throw "The driver catalog signature failed kernel-mode policy verification (exit $LASTEXITCODE)."
}

$members = @($inf) + @(
    (Join-Path $x64 'phdskmnt.sys'),
    (Join-Path $x64 'aimwrfltr.sys'),
    (Join-Path $x64 'awealloc.sys'),
    (Join-Path $x64 'deviodrv.sys'),
    (Join-Path $x64 'deviosvc.exe'),
    (Join-Path $x64 'VhdAccess.sys')
)
foreach ($member in $members) {
    Write-Host "Verifying catalog membership: $member"
    & $signtool verify /kp /v /c $catalog $member
    if ($LASTEXITCODE -ne 0) {
        throw "Catalog membership or kernel-mode trust verification failed for $member (exit $LASTEXITCODE)."
    }
}

Write-Host 'Win10 x64 driver catalog signature and package member checks passed.'
