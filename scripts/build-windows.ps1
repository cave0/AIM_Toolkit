$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$mingwRoot = $env:AIMTK_MINGW_ROOT
if ([string]::IsNullOrWhiteSpace($mingwRoot)) {
    throw 'AIMTK_MINGW_ROOT must point to the extracted mingw64 directory.'
}
$mingwRoot = (Resolve-Path $mingwRoot).Path
$bin = Join-Path $mingwRoot 'bin'
$gcc = Join-Path $bin 'gcc.exe'
$windres = Join-Path $bin 'windres.exe'
$objdump = Join-Path $bin 'objdump.exe'
foreach ($tool in @($gcc, $windres, $objdump)) {
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
        throw "Required MinGW tool not found: $tool"
    }
}

$target = (& $gcc -dumpmachine | Out-String).Trim()
if ($LASTEXITCODE -ne 0 -or $target -notmatch '^x86_64-w64-mingw32$') {
    throw "Expected x86_64-w64-mingw32 compiler target; found '$target'."
}
$version = (& $gcc --version | Select-Object -First 1 | Out-String).Trim()
Write-Host "Compiler: $version"
Write-Host "Target:   $target"

# The legacy component batch files resolve the compiler as %~d0\mingw64\bin.
# Mirror the documented layout by placing a junction at the source drive root.
$driveRoot = [System.IO.Path]::GetPathRoot($repoRoot)
$toolchainLink = Join-Path $driveRoot 'mingw64'
if (Test-Path -LiteralPath $toolchainLink) {
    $item = Get-Item -LiteralPath $toolchainLink -Force
    if (-not ($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint)) {
        throw "Refusing to overwrite existing path: $toolchainLink"
    }
} else {
    New-Item -ItemType Junction -Path $toolchainLink -Target $mingwRoot | Out-Null
}

$projects = @(
    @{ Directory = 'AIMtk-Dlg'; Executable = 'AIMtk-Dlg.exe' },
    @{ Directory = 'AIMtk-svc'; Executable = 'AIMtk-svc.exe' },
    @{ Directory = 'AIMtk-cli'; Executable = 'aimtk-cli.exe' },
    @{ Directory = 'install'; Executable = 'config.exe' },
    @{ Directory = 'MountImg'; Executable = 'MountImg.exe' },
    @{ Directory = 'RamDiskUI'; Executable = 'RamDiskUI.exe' },
    @{ Directory = 'RamDyn'; Executable = 'RamDyn.exe' }
)

$outDir = Join-Path $repoRoot 'out\windows-x64'
if (Test-Path -LiteralPath $outDir) {
    Remove-Item -LiteralPath $outDir -Recurse -Force
}
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

foreach ($project in $projects) {
    $projectDir = Join-Path $repoRoot $project.Directory
    $executable = Join-Path $projectDir $project.Executable
    if (Test-Path -LiteralPath $executable) {
        Remove-Item -LiteralPath $executable -Force
    }

    Write-Host "Building $($project.Directory)\$($project.Executable)"
    Push-Location $projectDir
    try {
        & $env:ComSpec /d /c 'call comp.bat -'
        $batchExit = $LASTEXITCODE
        if ($batchExit -ne 0) {
            throw "Build script failed for $($project.Directory) with exit code $batchExit."
        }
    }
    finally {
        Pop-Location
    }

    if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
        throw "Expected executable was not produced: $executable"
    }
    $binaryInfo = (& $objdump -f $executable 2>&1 | Out-String)
    if ($LASTEXITCODE -ne 0 -or $binaryInfo -notmatch 'file format pei-x86-64') {
        throw "Output is not a valid x64 PE executable: $executable`n$binaryInfo"
    }
    Copy-Item -LiteralPath $executable -Destination (Join-Path $outDir $project.Executable) -Force
}

Write-Host "Built and verified $($projects.Count) x64 PE executables."
Get-ChildItem -LiteralPath $outDir -File | Sort-Object Name | Format-Table Name, Length -AutoSize
