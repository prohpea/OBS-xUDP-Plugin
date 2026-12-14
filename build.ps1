param(
    [switch]$Clean,
    [switch]$SkipSetup,
    [switch]$NoPause,
    [string]$ObsDir = "C:\Program Files\obs-studio"
)

$ErrorActionPreference = "Stop"

$RepoRoot  = $PSScriptRoot
$BuildDir  = Join-Path $RepoRoot "build"
$CmakeExe  = Join-Path $RepoRoot "tools\cmake\bin\cmake.exe"
$SdkHeader = Join-Path $RepoRoot "deps\obs-sdk\include\obs-module.h"
$SdkLib    = Join-Path $RepoRoot "deps\obs-sdk\lib\obs.lib"
$SetupPs1  = Join-Path $RepoRoot "scripts\setup-build-env.ps1"

function Find-VsVcvars64 {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($installPath) {
            $vcvars = Join-Path ($installPath | Select-Object -First 1).Trim() "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $vcvars) { return $vcvars }
        }
    }
    return $null
}

$vcvars64 = Find-VsVcvars64
$cmakeCmd = if (Test-Path $CmakeExe) { $CmakeExe } else { (Get-Command cmake.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -First 1) }

$needsSetup = (-not $vcvars64) -or (-not $cmakeCmd) -or (-not (Test-Path $SdkHeader)) -or (-not (Test-Path $SdkLib))
if ($needsSetup) {
    if ($SkipSetup) {
        throw "Build prerequisites missing. Run scripts\setup-build-env.ps1 first."
    }
    Write-Host "[INFO] Missing prerequisites detected; running scripts\setup-build-env.ps1..."
    & $SetupPs1 -ObsDir $ObsDir
    if ($LASTEXITCODE -ne 0) {
        throw "setup-build-env.ps1 failed with exit code $LASTEXITCODE"
    }
    $vcvars64 = Find-VsVcvars64
    $cmakeCmd = if (Test-Path $CmakeExe) { $CmakeExe } else { (Get-Command cmake.exe -ErrorAction Stop).Source }
}

if (-not $vcvars64) { throw "MSVC vcvars64.bat not found." }
if (-not (Test-Path $SdkHeader) -or -not (Test-Path $SdkLib)) { throw "OBS SDK files missing under deps\obs-sdk." }

if ($Clean -and (Test-Path $BuildDir)) {
    Write-Host "[INFO] Cleaning $BuildDir..."
    Remove-Item -Recurse -Force $BuildDir
}

Write-Host "[1/4] Configuring CMake (Visual Studio 17 2022, x64)..."
& cmd.exe /c "call `"$vcvars64`" >nul && `"$cmakeCmd`" -S `"$RepoRoot`" -B `"$BuildDir`" -G `"Visual Studio 17 2022`" -A x64"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed with exit code $LASTEXITCODE" }

Write-Host "[2/4] Building Release x64..."
& cmd.exe /c "call `"$vcvars64`" >nul && `"$cmakeCmd`" --build `"$BuildDir`" --config Release"
if ($LASTEXITCODE -ne 0) { throw "CMake build failed with exit code $LASTEXITCODE" }

$testExe = Join-Path $BuildDir "Release\test_udp_protocol.exe"
if (-not (Test-Path $testExe)) { throw "Missing test executable: $testExe" }

Write-Host "[3/4] Running test_udp_protocol.exe..."
& $testExe
if ($LASTEXITCODE -ne 0) { throw "test_udp_protocol.exe failed with exit code $LASTEXITCODE" }

$builtDll = Join-Path $BuildDir "Release\obs-color-correction.dll"
if (-not (Test-Path $builtDll)) { throw "Missing built DLL: $builtDll" }

$dstDir = Join-Path $RepoRoot "obs-plugins\64bit"
if (-not (Test-Path $dstDir)) {
    New-Item -ItemType Directory -Path $dstDir -Force | Out-Null
}
$dstDll = Join-Path $dstDir "obs-color-correction.dll"

Write-Host "[4/4] Installing built DLL to obs-plugins\64bit\obs-color-correction.dll..."
Copy-Item -Path $builtDll -Destination $dstDll -Force

$srcHash = (Get-FileHash $builtDll -Algorithm SHA256).Hash
$dstHash = (Get-FileHash $dstDll -Algorithm SHA256).Hash
if ($srcHash -ne $dstHash) {
    throw "Post-copy SHA-256 mismatch: $srcHash != $dstHash"
}
$size = (Get-Item $dstDll).Length
Write-Host "[SUCCESS] Built & verified obs-color-correction.dll ($size bytes, SHA-256: $dstHash)"
