param(
    [string]$ObsDir = "C:\Program Files\obs-studio"
)

$ErrorActionPreference = "Stop"

$RepoRoot   = Split-Path -Parent $PSScriptRoot
$ToolsDir   = Join-Path $RepoRoot "tools"
$CmakeDir   = Join-Path $ToolsDir "cmake"
$CmakeExe   = Join-Path $CmakeDir "bin\cmake.exe"
$SdkDir     = Join-Path $RepoRoot "deps\obs-sdk"
$SdkInclude = Join-Path $SdkDir "include"
$SdkLibDir  = Join-Path $SdkDir "lib"
$ObsLib     = Join-Path $SdkLibDir "obs.lib"
$ObsDef     = Join-Path $SdkLibDir "obs.def"

$CmakeVersion = "3.30.5"
$CmakeUrl     = "https://github.com/Kitware/CMake/releases/download/v$CmakeVersion/cmake-$CmakeVersion-windows-x86_64.zip"
$ObsTag       = "30.0.0"
$ObsSrcUrl    = "https://github.com/obsproject/obs-studio/archive/refs/tags/$ObsTag.tar.gz"
$VsBtUrl      = "https://aka.ms/vs/17/release/vs_buildtools.exe"

function Test-IsAdmin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $pr = New-Object Security.Principal.WindowsPrincipal($id)
    return $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Find-VsVcvars64 {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($installPath) {
            $vcvars = Join-Path ($installPath | Select-Object -First 1).Trim() "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $vcvars) { return $vcvars }
        }
    }
    $fallbackRoots = @(
        "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools",
        "$env:ProgramFiles\Microsoft Visual Studio\2022\BuildTools",
        "$env:ProgramFiles\Microsoft Visual Studio\2022\Community",
        "$env:ProgramFiles\Microsoft Visual Studio\2022\Professional",
        "$env:ProgramFiles\Microsoft Visual Studio\2022\Enterprise"
    )
    foreach ($root in $fallbackRoots) {
        $vcvars = Join-Path $root "VC\Auxiliary\Build\vcvars64.bat"
        if (Test-Path $vcvars) { return $vcvars }
    }
    return $null
}

function Invoke-CurlDownload([string]$Url, [string]$OutFile) {
    $parent = Split-Path -Parent $OutFile
    if ($parent -and -not (Test-Path $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    & curl.exe -fL --retry 3 --retry-delay 2 -o $OutFile $Url
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $OutFile)) {
        throw "Failed to download $Url (curl exit code $LASTEXITCODE)"
    }
}

Write-Host "=== OBS xUDP v3.0 Build Environment Setup ==="

# 1. Portable CMake x64
if (-not (Test-Path $CmakeExe)) {
    Write-Host "[1/4] Downloading portable CMake $CmakeVersion x64..."
    $tmpZip = Join-Path $env:TEMP "cmake-$CmakeVersion-windows-x86_64.zip"
    $tmpExt = Join-Path $env:TEMP ("cmake_extract_" + [Guid]::NewGuid().ToString("N"))
    try {
        Invoke-CurlDownload -Url $CmakeUrl -OutFile $tmpZip
        New-Item -ItemType Directory -Path $tmpExt -Force | Out-Null
        & tar.exe -xf $tmpZip -C $tmpExt
        if ($LASTEXITCODE -ne 0) { throw "tar.exe failed extracting CMake zip" }
        $inner = Join-Path $tmpExt "cmake-$CmakeVersion-windows-x86_64"
        if (-not (Test-Path (Join-Path $inner "bin\cmake.exe"))) {
            throw "Extracted CMake binary not found under $inner"
        }
        if (Test-Path $CmakeDir) { Remove-Item -Recurse -Force $CmakeDir }
        New-Item -ItemType Directory -Path $ToolsDir -Force | Out-Null
        Move-Item -Path $inner -Destination $CmakeDir
    } finally {
        Remove-Item -Force -ErrorAction SilentlyContinue $tmpZip
        if (Test-Path $tmpExt) { Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $tmpExt }
    }
}
$cmakeVerOut = (& $CmakeExe --version | Select-Object -First 1)
Write-Host "[OK] CMake: $CmakeExe ($cmakeVerOut)"

# 2. OBS Studio 30.0.0 libobs headers + obsconfig.h
$obsModuleH = Join-Path $SdkInclude "obs-module.h"
$obsConfigH = Join-Path $SdkInclude "obsconfig.h"
if (-not (Test-Path $obsModuleH) -or -not (Test-Path $obsConfigH)) {
    Write-Host "[2/4] Downloading OBS Studio $ObsTag libobs headers..."
    $tmpTgz = Join-Path $env:TEMP "obs-studio-$ObsTag.tar.gz"
    $tmpExt = Join-Path $env:TEMP ("obs_extract_" + [Guid]::NewGuid().ToString("N"))
    try {
        Invoke-CurlDownload -Url $ObsSrcUrl -OutFile $tmpTgz
        New-Item -ItemType Directory -Path $tmpExt -Force | Out-Null
        & tar.exe -xzf $tmpTgz -C $tmpExt "obs-studio-$ObsTag/libobs"
        if ($LASTEXITCODE -ne 0) { throw "tar.exe failed extracting libobs headers" }
        $extractedLibobs = Join-Path $tmpExt "obs-studio-$ObsTag\libobs"
        if (-not (Test-Path (Join-Path $extractedLibobs "obs-module.h"))) {
            throw "obs-module.h missing in extracted archive"
        }
        if (Test-Path $SdkInclude) { Remove-Item -Recurse -Force $SdkInclude }
        New-Item -ItemType Directory -Path $SdkInclude -Force | Out-Null
        Copy-Item -Path (Join-Path $extractedLibobs "*") -Destination $SdkInclude -Recurse -Force

        $obsConfigContent = @"
#pragma once

#ifndef OBS_VERSION
#define OBS_VERSION "30.0.0"
#endif
#ifndef OBS_DATA_PATH
#define OBS_DATA_PATH ""
#endif
#ifndef OBS_INSTALL_PREFIX
#define OBS_INSTALL_PREFIX ""
#endif
#ifndef OBS_PLUGIN_DESTINATION
#define OBS_PLUGIN_DESTINATION ""
#endif
#ifndef OBS_RELATIVE_PREFIX
#define OBS_RELATIVE_PREFIX ""
#endif

#define LIBOBS_API_MAJOR_VER 30
#define LIBOBS_API_MINOR_VER 0
#define LIBOBS_API_PATCH_VER 0
#define LIBOBS_API_VER ((LIBOBS_API_MAJOR_VER << 24) | (LIBOBS_API_MINOR_VER << 16) | LIBOBS_API_PATCH_VER)
"@
        [System.IO.File]::WriteAllText($obsConfigH, $obsConfigContent, [System.Text.Encoding]::ASCII)
    } finally {
        Remove-Item -Force -ErrorAction SilentlyContinue $tmpTgz
        if (Test-Path $tmpExt) { Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $tmpExt }
    }
}
Write-Host "[OK] OBS headers: $SdkInclude"

# 3. MSVC x64 Build Tools (cl.exe, lib.exe, dumpbin.exe, Windows SDK)
$vcvars64 = Find-VsVcvars64
if (-not $vcvars64) {
    Write-Host "[3/4] MSVC x64 Build Tools not found. Downloading Visual Studio Build Tools..."
    $vsInstaller = Join-Path $env:TEMP "vs_buildtools.exe"
    Invoke-CurlDownload -Url $VsBtUrl -OutFile $vsInstaller
    $vsArgs = "--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive --norestart --wait"
    Write-Host "Installing VCTools + Windows SDK (this may take a few minutes)..."
    if (-not (Test-IsAdmin)) {
        $proc = Start-Process -FilePath $vsInstaller -ArgumentList $vsArgs -Verb RunAs -Wait -PassThru
    } else {
        $proc = Start-Process -FilePath $vsInstaller -ArgumentList $vsArgs -Wait -PassThru
    }
    if ($proc.ExitCode -eq 3010) {
        Write-Warning "VS Build Tools installer exited with 3010 (reboot recommended)."
    } elseif ($proc.ExitCode -ne 0) {
        throw "VS Build Tools installer failed with exit code $($proc.ExitCode)"
    }
    $vcvars64 = Find-VsVcvars64
    if (-not $vcvars64) {
        throw "MSVC vcvars64.bat still not found after installation."
    }
}
Write-Host "[OK] MSVC vcvars64: $vcvars64"

# Verify cl.exe, lib.exe, dumpbin.exe and header inclusion
$probeC = Join-Path $env:TEMP ("obs_hdr_probe_" + [Guid]::NewGuid().ToString("N") + ".c")
try {
    $probeSrc = @"
#include <obs-module.h>
#include <graphics/graphics.h>
#include <util/platform.h>
uint32_t probe_ver(void) { return LIBOBS_API_VER; }
"@
    [System.IO.File]::WriteAllText($probeC, $probeSrc, [System.Text.Encoding]::ASCII)
    $cmdLine = "call `"$vcvars64`" >nul && where cl.exe && where lib.exe && where dumpbin.exe && cl.exe /nologo /Zs /TC /I `"$SdkInclude`" `"$probeC`""
    $verifyOut = & cmd.exe /c $cmdLine 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "MSVC toolchain / OBS header check failed:`n$($verifyOut -join "`n")"
    }
} finally {
    Remove-Item -Force -ErrorAction SilentlyContinue $probeC
}
Write-Host "[OK] cl.exe / lib.exe / dumpbin.exe verified & #include <obs-module.h> compiles cleanly."

# 4. Generate deps\obs-sdk\lib\obs.lib from local obs.dll
$obsDll = Join-Path $ObsDir "bin\64bit\obs.dll"
if (-not (Test-Path $obsDll)) {
    throw "OBS obs.dll not found at: $obsDll. Pass -ObsDir if OBS Studio is installed elsewhere."
}

if (-not (Test-Path $ObsLib)) {
    Write-Host "[4/4] Generating obs.lib from $obsDll..."
    if (-not (Test-Path $SdkLibDir)) {
        New-Item -ItemType Directory -Path $SdkLibDir -Force | Out-Null
    }
    $dumpOut = & cmd.exe /c "call `"$vcvars64`" >nul && dumpbin /NOLOGO /EXPORTS `"$obsDll`"" 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "dumpbin /EXPORTS failed:`n$($dumpOut -join "`n")"
    }

    $exports = New-Object System.Collections.Generic.List[string]
    $inTable = $false
    foreach ($line in $dumpOut) {
        if ($line -match '^\s*ordinal\s+hint\s+RVA\s+name\s*$') {
            $inTable = $true
            continue
        }
        if ($inTable) {
            if ($line -match '^\s*Summary\s*$') { break }
            if ($line -match '^\s*\d+\s+[0-9A-Fa-f]+\s+(?:[0-9A-Fa-f]{8}\s+)?([^\s(]+)') {
                $sym = $Matches[1].Trim()
                if ($sym -and $sym -ne '[NONAME]') {
                    $exports.Add($sym)
                }
            }
        }
    }
    if ($exports.Count -lt 500) {
        throw "Unexpectedly low export count ($($exports.Count)) parsed from $obsDll"
    }

    $defLines = New-Object System.Collections.Generic.List[string]
    $defLines.Add("LIBRARY obs")
    $defLines.Add("EXPORTS")
    foreach ($sym in $exports) {
        $defLines.Add("    $sym")
    }
    [System.IO.File]::WriteAllLines($ObsDef, $defLines, [System.Text.Encoding]::ASCII)

    $libOut = & cmd.exe /c "call `"$vcvars64`" >nul && lib /NOLOGO /DEF:`"$ObsDef`" /OUT:`"$ObsLib`" /MACHINE:X64" 2>&1
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $ObsLib)) {
        throw "lib.exe failed generating obs.lib:`n$($libOut -join "`n")"
    }
    Write-Host "[OK] Generated $ObsLib ($($exports.Count) exports)"
} else {
    Write-Host "[OK] obs.lib already exists: $ObsLib"
}

Write-Host "=== Setup complete ==="
