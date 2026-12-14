param(
    [string]$ObsDir = "",
    [switch]$Uninstall,
    [switch]$ElevateIfNeeded,
    [switch]$NoPause,
    [switch]$PauseOnExit
)

$ErrorActionPreference = "Stop"

function Test-IsAdministrator {
    $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Test-IsProgramFilesPath {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) {
        return $false
    }
    $full = [System.IO.Path]::GetFullPath($Path).TrimEnd('\')
    $pfRoots = @($env:ProgramFiles, ${env:ProgramFiles(x86)}) | Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
    foreach ($root in $pfRoots) {
        $normRoot = [System.IO.Path]::GetFullPath($root).TrimEnd('\')
        if ($full.Equals($normRoot, [StringComparison]::OrdinalIgnoreCase) -or
            $full.StartsWith($normRoot + '\', [StringComparison]::OrdinalIgnoreCase)) {
            return $true
        }
    }
    return $false
}

function Test-DirWritable {
    param([string]$DirPath)
    if ([string]::IsNullOrWhiteSpace($DirPath) -or (-not (Test-Path -LiteralPath $DirPath))) {
        return $false
    }
    $probe = Join-Path $DirPath (".xudp_write_probe_" + [Guid]::NewGuid().ToString("N"))
    try {
        [System.IO.File]::WriteAllText($probe, "")
        Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue
        return $true
    } catch {
        return $false
    }
}

function Test-ValidObsDir {
    param([string]$DirPath)
    if ([string]::IsNullOrWhiteSpace($DirPath)) {
        return $false
    }
    return (Test-Path -LiteralPath (Join-Path $DirPath "bin\64bit\obs64.exe"))
}

function Find-ObsStudioDir {
    param([string]$ExplicitDir)

    if (-not [string]::IsNullOrWhiteSpace($ExplicitDir)) {
        if (Test-ValidObsDir -DirPath $ExplicitDir) {
            return (Resolve-Path -LiteralPath $ExplicitDir).Path
        }
        return $null
    }

    # 1. Running obs64.exe path (handles portable and custom installs automatically)
    try {
        foreach ($proc in (Get-Process -Name "obs64" -ErrorAction SilentlyContinue)) {
            if (-not [string]::IsNullOrWhiteSpace($proc.Path)) {
                $candidate = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $proc.Path))
                if (Test-ValidObsDir -DirPath $candidate) {
                    return $candidate
                }
            }
        }
    } catch {}

    # 2. Registry (standard NSIS + Uninstall + Steam App 1905180)
    $regDefaultKeys = @(
        "HKLM:\SOFTWARE\OBS Studio",
        "HKLM:\SOFTWARE\WOW6432Node\OBS Studio",
        "HKCU:\SOFTWARE\OBS Studio"
    )
    foreach ($key in $regDefaultKeys) {
        try {
            $val = (Get-ItemProperty -Path $key -ErrorAction SilentlyContinue).'(default)'
            if (Test-ValidObsDir -DirPath $val) {
                return $val
            }
        } catch {}
    }

    $uninstallKeys = @(
        "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\OBS Studio",
        "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\OBS Studio",
        "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 1905180",
        "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 1905180"
    )
    foreach ($key in $uninstallKeys) {
        try {
            $val = (Get-ItemProperty -Path $key -ErrorAction SilentlyContinue).InstallLocation
            if (Test-ValidObsDir -DirPath $val) {
                return $val
            }
        } catch {}
    }

    # 3. Steam library folders
    $steamCandidates = New-Object System.Collections.Generic.List[string]
    $steamCandidates.Add("C:\Program Files (x86)\Steam\steamapps\common\OBS Studio")
    try {
        $steamPath = (Get-ItemProperty -Path "HKCU:\Software\Valve\Steam" -ErrorAction SilentlyContinue).SteamPath
        if (-not [string]::IsNullOrWhiteSpace($steamPath)) {
            $steamNorm = $steamPath.Replace('/', '\')
            $steamCandidates.Add((Join-Path $steamNorm "steamapps\common\OBS Studio"))
            $vdf = Join-Path $steamNorm "steamapps\libraryfolders.vdf"
            if (Test-Path -LiteralPath $vdf) {
                foreach ($line in (Get-Content -LiteralPath $vdf -ErrorAction SilentlyContinue)) {
                    if ($line -match '"path"\s+"([^"]+)"') {
                        $libPath = $Matches[1].Replace('\\', '\')
                        $steamCandidates.Add((Join-Path $libPath "steamapps\common\OBS Studio"))
                    }
                }
            }
        }
    } catch {}
    foreach ($p in $steamCandidates) {
        if (Test-ValidObsDir -DirPath $p) {
            return $p
        }
    }

    # 4. Standard fallback directories
    $commonPaths = @(
        "C:\Program Files\obs-studio",
        "D:\Program Files\obs-studio",
        "C:\Program Files (x86)\obs-studio"
    )
    foreach ($p in $commonPaths) {
        if (Test-ValidObsDir -DirPath $p) {
            return $p
        }
    }
    return $null
}

function Invoke-SelfElevate {
    param(
        [string]$ScriptPath,
        [string]$TargetObsDir,
        [bool]$IsUninstall,
        [bool]$PauseAfter
    )

    $argList = New-Object System.Collections.Generic.List[string]
    $argList.Add("-NoProfile")
    $argList.Add("-ExecutionPolicy")
    $argList.Add("Bypass")
    $argList.Add("-File")
    $argList.Add(('"' + $ScriptPath.Replace('"', '\"') + '"'))
    if (-not [string]::IsNullOrWhiteSpace($TargetObsDir)) {
        $argList.Add("-ObsDir")
        $argList.Add(('"' + $TargetObsDir.Replace('"', '\"') + '"'))
    }
    if ($IsUninstall) {
        $argList.Add("-Uninstall")
    }
    if ($PauseAfter) {
        $argList.Add("-PauseOnExit")
    }

    $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
    $proc = Start-Process -FilePath $psExe -ArgumentList $argList -Verb RunAs -Wait -PassThru
    return $proc.ExitCode
}

function Stop-ObsProcessSafe {
    param([string]$TargetObsDir)

    $script:ObsForceClosed = $false
    $normTarget = [System.IO.Path]::GetFullPath($TargetObsDir).TrimEnd('\') + '\'
    $matching = @()
    foreach ($p in (Get-Process -Name "obs64" -ErrorAction SilentlyContinue)) {
        try {
            if (-not [string]::IsNullOrWhiteSpace($p.Path)) {
                $exeFull = [System.IO.Path]::GetFullPath($p.Path)
                if ($exeFull.StartsWith($normTarget, [StringComparison]::OrdinalIgnoreCase)) {
                    $matching += $p
                }
            }
        } catch {}
    }

    if ($matching.Count -eq 0) {
        return
    }

    foreach ($p in $matching) {
        try {
            if ($p.MainWindowHandle -ne 0) {
                $null = $p.CloseMainWindow()
            }
        } catch {}
    }

    $waitDeadline = (Get-Date).AddSeconds(4)
    while ((Get-Date) -lt $waitDeadline) {
        $stillAlive = $matching | Where-Object { -not $_.HasExited }
        if (-not $stillAlive) {
            return
        }
        Start-Sleep -Milliseconds 200
    }

    $remaining = $matching | Where-Object { -not $_.HasExited }
    if ($remaining) {
        Write-Host "[*] OBS did not exit within 4s, forcing close..." -ForegroundColor Yellow
        $remaining | Stop-Process -Force
        $script:ObsForceClosed = $true
        $killDeadline = (Get-Date).AddSeconds(3)
        while ((Get-Date) -lt $killDeadline) {
            $stillAlive = $remaining | Where-Object { -not $_.HasExited }
            if (-not $stillAlive) {
                break
            }
            Start-Sleep -Milliseconds 150
        }
    }
}

function Wait-FileUnlocked {
    param(
        [string]$Path,
        [int]$TimeoutMs = 3000
    )
    if (-not (Test-Path -LiteralPath $Path)) {
        return $true
    }
    $deadline = (Get-Date).AddMilliseconds($TimeoutMs)
    while ($true) {
        try {
            $fs = [System.IO.File]::Open($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
            $fs.Close()
            return $true
        } catch {
            if ((Get-Date) -ge $deadline) {
                return $false
            }
            Start-Sleep -Milliseconds 150
        }
    }
}

function Get-DllSemVer {
    param([string]$DllPath)
    if (-not (Test-Path -LiteralPath $DllPath)) {
        return $null
    }
    try {
        $verInfo = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($DllPath)
        $raw = $verInfo.ProductVersion
        if ([string]::IsNullOrWhiteSpace($raw)) {
            $raw = $verInfo.FileVersion
        }
        if ($raw -match '(\d+\.\d+(?:\.\d+)?)') {
            $parsed = $null
            if ([version]::TryParse($Matches[1], [ref]$parsed)) {
                return $parsed
            }
        }
    } catch {}
    return $null
}

function Test-ObsVideoFpsConfig {
    param(
        [string]$ObsDir = "",
        [string]$AppDataProfilesDir = ""
    )

    $profileRoots = New-Object System.Collections.Generic.List[string]
    if (-not [string]::IsNullOrWhiteSpace($AppDataProfilesDir)) {
        $profileRoots.Add($AppDataProfilesDir)
    } elseif (-not [string]::IsNullOrWhiteSpace($env:APPDATA)) {
        $profileRoots.Add((Join-Path $env:APPDATA "obs-studio\basic\profiles"))
    }
    if (-not [string]::IsNullOrWhiteSpace($ObsDir)) {
        $profileRoots.Add((Join-Path $ObsDir "config\obs-studio\basic\profiles"))
    }

    $seenPaths = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $iniFiles = New-Object System.Collections.Generic.List[System.IO.FileInfo]
    foreach ($root in $profileRoots) {
        if (-not (Test-Path -LiteralPath $root)) {
            continue
        }
        foreach ($ini in (Get-ChildItem -LiteralPath $root -Recurse -Filter "basic.ini" -ErrorAction SilentlyContinue)) {
            if ($seenPaths.Add($ini.FullName)) {
                $iniFiles.Add($ini)
            }
        }
    }

    foreach ($ini in $iniFiles) {
        $inVideo = $false
        $vals = @{}
        foreach ($line in (Get-Content -LiteralPath $ini.FullName -ErrorAction SilentlyContinue)) {
            $trimmed = $line.Trim()
            if ([string]::IsNullOrWhiteSpace($trimmed) -or $trimmed.StartsWith('#') -or $trimmed.StartsWith(';')) {
                continue
            }
            if ($trimmed -match '^\[(.+)\]$') {
                $inVideo = ($Matches[1] -eq "Video")
                continue
            }
            if ($inVideo -and $trimmed -match '^([^=]+)=(.*)$') {
                $vals[$Matches[1].Trim()] = $Matches[2].Trim()
            }
        }
        if ($vals.Count -eq 0) {
            continue
        }

        $fps = $null
        $fpsType = $vals["FPSType"]
        $inv = [System.Globalization.CultureInfo]::InvariantCulture
        try {
            if ([string]::IsNullOrWhiteSpace($fpsType)) {
                if ($vals.ContainsKey("FPSCommon") -and ($vals["FPSCommon"] -match '^\s*([0-9]+(?:\.[0-9]+)?)')) {
                    $fps = [double]::Parse($Matches[1], $inv)
                } else {
                    # Fresh OBS profiles omit FPSType and default to 30 FPS
                    $fps = 30.0
                }
            } elseif ($fpsType -eq "0" -and $vals.ContainsKey("FPSCommon")) {
                if ($vals["FPSCommon"] -match '^\s*([0-9]+(?:\.[0-9]+)?)') {
                    $fps = [double]::Parse($Matches[1], $inv)
                }
            } elseif ($fpsType -eq "1" -and $vals.ContainsKey("FPSInt")) {
                $fps = [double]::Parse($vals["FPSInt"], $inv)
            } elseif ($fpsType -eq "2" -and $vals.ContainsKey("FPSNum") -and $vals.ContainsKey("FPSDen")) {
                $den = [double]::Parse($vals["FPSDen"], $inv)
                if ($den -gt 0) {
                    $fps = [double]::Parse($vals["FPSNum"], $inv) / $den
                }
            }
        } catch {}

        if ($null -ne $fps) {
            $profileName = Split-Path -Leaf (Split-Path -Parent $ini.FullName)
            $fpsRounded = [math]::Round($fps, 2)
            if ($fps -lt 144) {
                Write-Host "[WARN] OBS profile '$profileName' Video FPS is $fpsRounded (< 144)." -ForegroundColor Yellow
                Write-Host "       Open OBS -> Settings -> Video and set FPS to 144 or 240 so xUDP is not capped at 60 FPS." -ForegroundColor Yellow
            } else {
                Write-Host "[OK] OBS profile '$profileName' Video FPS is $fpsRounded FPS." -ForegroundColor Green
            }
        }
    }
}

# Allow dot-sourcing for unit tests without running the installer
if ($MyInvocation.InvocationName -eq '.') {
    return
}

Write-Host "========================================================" -ForegroundColor Cyan
Write-Host "   OBS xUDP PLUGIN v3.0 (144-240 FPS / PORT 5000)       " -ForegroundColor Yellow
Write-Host "========================================================" -ForegroundColor Cyan

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$srcPlugin = Join-Path $scriptDir "obs-plugins\64bit\obs-color-correction.dll"
$srcTurbo  = Join-Path $scriptDir "bin\64bit\turbojpeg.dll"
if (-not (Test-Path -LiteralPath $srcTurbo)) {
    $srcTurbo = Join-Path $scriptDir "obs-plugins\64bit\turbojpeg.dll"
}

# Validate source plugin BEFORE closing running OBS
if (-not $Uninstall) {
    if (-not (Test-Path -LiteralPath $srcPlugin)) {
        Write-Host "[ERROR] Missing source DLL: $srcPlugin" -ForegroundColor Red
        Exit 1
    }
    if (-not (Test-Path -LiteralPath $srcTurbo)) {
        Write-Host "[ERROR] Missing source DLL: $srcTurbo" -ForegroundColor Red
        Exit 1
    }
}

$resolvedObsDir = Find-ObsStudioDir -ExplicitDir $ObsDir
if (-not $resolvedObsDir) {
    Write-Host "[ERROR] OBS Studio directory not found (missing bin\64bit\obs64.exe)." -ForegroundColor Red
    if ($ObsDir) {
        Write-Host "Checked custom path: $ObsDir" -ForegroundColor Yellow
    } else {
        Write-Host "Checked running obs64, Registry, Steam, and standard Program Files paths." -ForegroundColor Yellow
    }
    Write-Host "Note: Run this installer on PC1 (gaming PC with OBS Studio 64-bit) or pass -ObsDir <path>." -ForegroundColor Yellow
    Exit 1
}

$isAdmin = Test-IsAdministrator
$needsAdmin = (-not $isAdmin) -and ((Test-IsProgramFilesPath -Path $resolvedObsDir) -or (-not (Test-DirWritable -DirPath $resolvedObsDir)))
if ($needsAdmin) {
    if ($ElevateIfNeeded) {
        Write-Host "[*] Requesting Administrator privileges for $resolvedObsDir..." -ForegroundColor Yellow
        try {
            $pauseAfter = (-not $NoPause) -and ([string]::IsNullOrWhiteSpace($ObsDir)) -and (-not $Uninstall)
            $elevCode = Invoke-SelfElevate -ScriptPath $MyInvocation.MyCommand.Path -TargetObsDir $ObsDir -IsUninstall ([bool]$Uninstall) -PauseAfter $pauseAfter
            Exit $elevCode
        } catch {
            Write-Host "[ERROR] Administrator elevation canceled or failed: $_" -ForegroundColor Red
            Exit 1
        }
    } else {
        Write-Host "[ERROR] Please run install.bat or install.ps1 as Administrator." -ForegroundColor Red
        Exit 1
    }
}

$dstPlugin = Join-Path $resolvedObsDir "obs-plugins\64bit\obs-color-correction.dll"
$dstTurbo  = Join-Path $resolvedObsDir "bin\64bit\turbojpeg.dll"

Write-Host "[*] OBS Studio path: $resolvedObsDir" -ForegroundColor Gray
Write-Host "[1/3] Closing OBS Studio if running..." -ForegroundColor Gray
Stop-ObsProcessSafe -TargetObsDir $resolvedObsDir

if ($Uninstall) {
    Write-Host "[2/3] Removing OBS xUDP plugin..." -ForegroundColor Gray
    $pluginBak = "$dstPlugin.orig.bak"
    $turboBak  = "$dstTurbo.orig.bak"
    $changedAny = $false

    if (Test-Path -LiteralPath $pluginBak) {
        if (-not (Wait-FileUnlocked -Path $dstPlugin)) {
            Write-Host "[ERROR] File is locked by another process: $dstPlugin" -ForegroundColor Red
            Exit 1
        }
        Copy-Item -LiteralPath $pluginBak -Destination $dstPlugin -Force
        Remove-Item -LiteralPath $pluginBak -Force
        Write-Host "[OK] Restored previous obs-color-correction.dll from backup" -ForegroundColor Green
        $changedAny = $true
    } elseif (Test-Path -LiteralPath $dstPlugin) {
        if (-not (Wait-FileUnlocked -Path $dstPlugin)) {
            Write-Host "[ERROR] File is locked by another process: $dstPlugin" -ForegroundColor Red
            Exit 1
        }
        Remove-Item -LiteralPath $dstPlugin -Force
        Write-Host "[OK] Removed obs-color-correction.dll" -ForegroundColor Green
        $changedAny = $true
    } else {
        Write-Host "[INFO] obs-color-correction.dll is not installed (nothing to remove)." -ForegroundColor DarkGray
    }

    if (Test-Path -LiteralPath $turboBak) {
        if (-not (Wait-FileUnlocked -Path $dstTurbo)) {
            Write-Host "[ERROR] File is locked by another process: $dstTurbo" -ForegroundColor Red
            Exit 1
        }
        Copy-Item -LiteralPath $turboBak -Destination $dstTurbo -Force
        Remove-Item -LiteralPath $turboBak -Force
        Write-Host "[OK] Restored stock turbojpeg.dll" -ForegroundColor Green
        $changedAny = $true
    } else {
        Write-Host "[INFO] No turbojpeg.dll backup found (leaving OBS turbojpeg.dll untouched)." -ForegroundColor DarkGray
    }

    if ($changedAny) {
        Write-Host "`n[SUCCESS] Uninstall complete." -ForegroundColor Green
    } else {
        Write-Host "`n[DONE] Nothing to remove." -ForegroundColor Yellow
    }
    if ($PauseOnExit -and (-not $NoPause)) {
        Write-Host ""
        cmd /c pause
    }
    Exit 0
}

Write-Host "[2/3] Installing plugin DLL into OBS Studio..." -ForegroundColor Gray

$tmpPluginBak = "$dstPlugin.preinstall.tmp"
$tmpTurboBak  = "$dstTurbo.preinstall.tmp"
$hadPrevPlugin = Test-Path -LiteralPath $dstPlugin
$hadPrevTurbo  = Test-Path -LiteralPath $dstTurbo
$copiedTurbo   = $false
$createdPluginOrigBak = $false
$createdTurboOrigBak  = $false

function Restore-Rollback {
    Write-Host "[ROLLBACK] Restoring previous files..." -ForegroundColor Yellow
    if ($hadPrevPlugin -and (Test-Path -LiteralPath $tmpPluginBak)) {
        if (Wait-FileUnlocked -Path $dstPlugin) {
            try {
                Copy-Item -LiteralPath $tmpPluginBak -Destination $dstPlugin -Force
                Remove-Item -LiteralPath $tmpPluginBak -Force -ErrorAction SilentlyContinue
            } catch {}
        }
    } elseif ((-not $hadPrevPlugin) -and (Test-Path -LiteralPath $dstPlugin)) {
        if (Wait-FileUnlocked -Path $dstPlugin) {
            Remove-Item -LiteralPath $dstPlugin -Force -ErrorAction SilentlyContinue
        }
    }
    if ($createdPluginOrigBak -and (Test-Path -LiteralPath "$dstPlugin.orig.bak")) {
        Remove-Item -LiteralPath "$dstPlugin.orig.bak" -Force -ErrorAction SilentlyContinue
    }

    if ($copiedTurbo) {
        if ($hadPrevTurbo -and (Test-Path -LiteralPath $tmpTurboBak)) {
            if (Wait-FileUnlocked -Path $dstTurbo) {
                try {
                    Copy-Item -LiteralPath $tmpTurboBak -Destination $dstTurbo -Force
                    Remove-Item -LiteralPath $tmpTurboBak -Force -ErrorAction SilentlyContinue
                } catch {}
            }
        } elseif ((-not $hadPrevTurbo) -and (Test-Path -LiteralPath $dstTurbo)) {
            if (Wait-FileUnlocked -Path $dstTurbo) {
                Remove-Item -LiteralPath $dstTurbo -Force -ErrorAction SilentlyContinue
            }
        }
        if ($createdTurboOrigBak -and (Test-Path -LiteralPath "$dstTurbo.orig.bak")) {
            Remove-Item -LiteralPath "$dstTurbo.orig.bak" -Force -ErrorAction SilentlyContinue
        }
    }
}

$dstPluginHash = $null
try {
    Unblock-File -Path $srcPlugin, $srcTurbo -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstPlugin) | Out-Null
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstTurbo)  | Out-Null

    $srcPluginHash = (Get-FileHash -Algorithm SHA256 -Path $srcPlugin).Hash
    $srcTurboHash  = (Get-FileHash -Algorithm SHA256 -Path $srcTurbo).Hash

    if (-not (Wait-FileUnlocked -Path $dstPlugin)) {
        throw "Destination file is locked: $dstPlugin"
    }

    $needTurboCopy = $true
    if ($hadPrevTurbo) {
        $dstVer = Get-DllSemVer -DllPath $dstTurbo
        $minVer = [version]"3.1.3"
        $srcVer = Get-DllSemVer -DllPath $srcTurbo
        if ($srcVer -and ($srcVer -gt $minVer)) {
            $minVer = $srcVer
        }
        if ($dstVer -and ($dstVer -ge $minVer)) {
            $needTurboCopy = $false
            Write-Host "[INFO] OBS bin\64bit\turbojpeg.dll ($dstVer) is >= $minVer; skipping overwrite." -ForegroundColor DarkGray
        }
    }

    if ($needTurboCopy -and (-not (Wait-FileUnlocked -Path $dstTurbo))) {
        throw "Destination file is locked: $dstTurbo"
    }

    if ($hadPrevPlugin) {
        $dstPrevPluginHash = (Get-FileHash -Algorithm SHA256 -Path $dstPlugin).Hash
        if ((-not (Test-Path -LiteralPath "$dstPlugin.orig.bak")) -and ($dstPrevPluginHash -ne $srcPluginHash)) {
            Copy-Item -LiteralPath $dstPlugin -Destination "$dstPlugin.orig.bak" -Force
            $createdPluginOrigBak = $true
        }
        Copy-Item -LiteralPath $dstPlugin -Destination $tmpPluginBak -Force
    }

    Copy-Item -LiteralPath $srcPlugin -Destination $dstPlugin -Force
    Unblock-File -Path $dstPlugin -ErrorAction SilentlyContinue

    if ($needTurboCopy) {
        if ($hadPrevTurbo) {
            $dstPrevTurboHash = (Get-FileHash -Algorithm SHA256 -Path $dstTurbo).Hash
            if ((-not (Test-Path -LiteralPath "$dstTurbo.orig.bak")) -and ($dstPrevTurboHash -ne $srcTurboHash)) {
                Copy-Item -LiteralPath $dstTurbo -Destination "$dstTurbo.orig.bak" -Force
                $createdTurboOrigBak = $true
            }
            Copy-Item -LiteralPath $dstTurbo -Destination $tmpTurboBak -Force
        }
        $copiedTurbo = $true
        Copy-Item -LiteralPath $srcTurbo -Destination $dstTurbo -Force
        Unblock-File -Path $dstTurbo -ErrorAction SilentlyContinue
    }

    Write-Host "[3/3] Verifying SHA-256 after copy..." -ForegroundColor Gray
    $dstPluginHash = (Get-FileHash -Algorithm SHA256 -Path $dstPlugin).Hash
    if ($srcPluginHash -ne $dstPluginHash) {
        throw "SHA-256 mismatch after copying obs-color-correction.dll!"
    }
    if ($needTurboCopy) {
        $dstTurboHash = (Get-FileHash -Algorithm SHA256 -Path $dstTurbo).Hash
        if ($srcTurboHash -ne $dstTurboHash) {
            throw "SHA-256 mismatch after copying turbojpeg.dll!"
        }
    }

    Remove-Item -Path $tmpPluginBak, $tmpTurboBak -Force -ErrorAction SilentlyContinue
} catch {
    Restore-Rollback
    Write-Host "`n[FAILED] Could not install or verify files in OBS Studio: $_" -ForegroundColor Red
    Write-Host "Make sure OBS Studio is completely closed and run as Administrator." -ForegroundColor Yellow
    if ($PauseOnExit -and (-not $NoPause)) {
        Write-Host ""
        cmd /c pause
    }
    Exit 1
}

Write-Host "`n[SUCCESS] OBS xUDP Plugin v3.0 installed and verified!" -ForegroundColor Green
Write-Host "[SHA256] obs-color-correction.dll: $dstPluginHash" -ForegroundColor DarkGray
if ($script:ObsForceClosed) {
    Write-Host "[WARN] OBS was force-closed. If OBS shows a Safe Mode prompt on next launch, select Normal Launch so plugins stay enabled." -ForegroundColor Yellow
}

# Non-fatal FPS check runs strictly outside install try/catch
try {
    Test-ObsVideoFpsConfig -ObsDir $resolvedObsDir
} catch {
    Write-Host "[WARN] Could not inspect OBS profile FPS settings: $_" -ForegroundColor Yellow
}

if ($PauseOnExit -and (-not $NoPause)) {
    Write-Host ""
    cmd /c pause
}
Exit 0
