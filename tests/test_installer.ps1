$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$installPs1 = Join-Path $repoRoot "install.ps1"
$installBat = Join-Path $repoRoot "install.bat"

$testRoot = Join-Path $env:TEMP ("xudp_installer_test_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $testRoot -Force | Out-Null

$script:Failures = 0

function Assert-True {
    param(
        [bool]$Condition,
        [string]$Message
    )
    if ($Condition) {
        Write-Host "[PASS] $Message" -ForegroundColor Green
    } else {
        Write-Host "[FAIL] $Message" -ForegroundColor Red
        $script:Failures++
    }
}

function New-FakeObsDir {
    param(
        [string]$Path,
        [switch]$WithTurboJpeg
    )
    $bin64 = Join-Path $Path "bin\64bit"
    $plug64 = Join-Path $Path "obs-plugins\64bit"
    New-Item -ItemType Directory -Path $bin64 -Force | Out-Null
    New-Item -ItemType Directory -Path $plug64 -Force | Out-Null
    Set-Content -LiteralPath (Join-Path $bin64 "obs64.exe") -Value "fake-obs64" -Encoding Ascii
    if ($WithTurboJpeg) {
        $srcTurbo = Join-Path $repoRoot "obs-plugins\64bit\turbojpeg.dll"
        $dstTurbo = Join-Path $bin64 "turbojpeg.dll"
        Copy-Item -LiteralPath $srcTurbo -Destination $dstTurbo -Force
        (Get-Item -LiteralPath $dstTurbo).LastWriteTime = [datetime]"2020-01-01T00:00:00"
    }
}

try {
    Write-Host "=== OBS xUDP Installer Test Suite ===" -ForegroundColor Cyan

    # 0. ASCII-only safety check for PS 5.1
    foreach ($f in @($installPs1, $installBat)) {
        $bytes = [System.IO.File]::ReadAllBytes($f)
        $nonAscii = ($bytes | Where-Object { $_ -gt 127 }).Count
        Assert-True ($nonAscii -eq 0) "$(Split-Path -Leaf $f) is pure ASCII (NonAsciiBytes=$nonAscii)"
    }

    # 1a. Clean install when turbojpeg.dll is missing
    $fakeObs1 = Join-Path $testRoot "obs_clean"
    New-FakeObsDir -Path $fakeObs1
    $out1 = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installPs1 -ObsDir $fakeObs1 2>&1 | Out-String
    $ec1 = $LASTEXITCODE
    Assert-True ($ec1 -eq 0) "Clean install exits 0 (got $ec1)"
    Assert-True (Test-Path -LiteralPath (Join-Path $fakeObs1 "obs-plugins\64bit\obs-color-correction.dll")) "Clean install copies obs-color-correction.dll"
    Assert-True (Test-Path -LiteralPath (Join-Path $fakeObs1 "bin\64bit\turbojpeg.dll")) "Clean install copies missing turbojpeg.dll"

    # 1b. Install skips overwriting turbojpeg.dll when existing version >= 3.1.3
    $fakeObs2 = Join-Path $testRoot "obs_existing_tj"
    New-FakeObsDir -Path $fakeObs2 -WithTurboJpeg
    $tjDst = Join-Path $fakeObs2 "bin\64bit\turbojpeg.dll"
    $out2 = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installPs1 -ObsDir $fakeObs2 2>&1 | Out-String
    $ec2 = $LASTEXITCODE
    Assert-True ($ec2 -eq 0) "Install with existing turbojpeg >= 3.1.3 exits 0 (got $ec2)"
    $mtime = (Get-Item -LiteralPath $tjDst).LastWriteTime
    Assert-True ($mtime -eq [datetime]"2020-01-01T00:00:00") "Existing turbojpeg.dll >= 3.1.3 was NOT overwritten (mtime=$mtime)"
    Assert-True (-not (Test-Path -LiteralPath "$tjDst.orig.bak")) "No unnecessary turbojpeg.dll.orig.bak created"

    # 2. Uninstall with NO *.orig.bak removes obs-color-correction.dll and exits 0
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $fakeObs1 "obs-plugins\64bit\obs-color-correction.dll.orig.bak"))) "Precondition: no .orig.bak exists in clean install"
    $outUn = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installPs1 -ObsDir $fakeObs1 -Uninstall 2>&1 | Out-String
    $ecUn = $LASTEXITCODE
    Assert-True ($ecUn -eq 0) "-Uninstall exits 0 without .orig.bak (got $ecUn)"
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $fakeObs1 "obs-plugins\64bit\obs-color-correction.dll"))) "-Uninstall removed obs-color-correction.dll even with no .orig.bak"

    # 3. Test-ObsVideoFpsConfig: portable profile dir, FPSCommon=24 NTSC, missing FPSType (default 30)
    $fakePortable = Join-Path $testRoot "obs_portable"
    New-FakeObsDir -Path $fakePortable
    $profBase = Join-Path $fakePortable "config\obs-studio\basic\profiles"
    New-Item -ItemType Directory -Path (Join-Path $profBase "NTSC24") -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $profBase "FreshDefault") -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $profBase "High240") -Force | Out-Null

    Set-Content -LiteralPath (Join-Path $profBase "NTSC24\basic.ini") -Value @(
        "[Video]",
        "FPSType=0",
        "FPSCommon=24 NTSC"
    ) -Encoding Ascii

    Set-Content -LiteralPath (Join-Path $profBase "FreshDefault\basic.ini") -Value @(
        "[Video]",
        "BaseCX=1920",
        "BaseCY=1080"
    ) -Encoding Ascii

    Set-Content -LiteralPath (Join-Path $profBase "High240\basic.ini") -Value @(
        "[Video]",
        "FPSType=2",
        "FPSNum=240",
        "FPSDen=1"
    ) -Encoding Ascii

    . $installPs1
    $emptyAppData = Join-Path $testRoot "empty_appdata"
    $fpsOutput = & {
        Test-ObsVideoFpsConfig -ObsDir $fakePortable -AppDataProfilesDir $emptyAppData 6>&1 | Out-String
    }
    # Capture Write-Host via powershell child if 6>&1 not populated on older hosts
    if ([string]::IsNullOrWhiteSpace($fpsOutput)) {
        $fpsCmd = ". '$installPs1'; Test-ObsVideoFpsConfig -ObsDir '$fakePortable' -AppDataProfilesDir '$emptyAppData'"
        $fpsOutput = & powershell.exe -NoProfile -ExecutionPolicy Bypass -Command $fpsCmd 2>&1 | Out-String
    }
    Assert-True ($fpsOutput -match "NTSC24.*24") "Test-ObsVideoFpsConfig handles FPSCommon=24 NTSC and warns (<144)"
    Assert-True ($fpsOutput -match "FreshDefault.*30") "Test-ObsVideoFpsConfig warns on missing FPSType (defaults to 30 FPS)"
    Assert-True ($fpsOutput -match "\[OK\].*High240.*240") "Test-ObsVideoFpsConfig reports OK for portable 240 FPS profile"

    # 4. install.bat argument forwarding with '&' and spaces in path
    $fakeAmp = Join-Path $testRoot "OBS & Test"
    New-FakeObsDir -Path $fakeAmp
    $batInstallOut = & cmd.exe /c "`"$installBat`" -ObsDir `"$fakeAmp`" -NoPause" 2>&1 | Out-String
    $ecBatInstall = $LASTEXITCODE
    Assert-True ($ecBatInstall -eq 0) "install.bat with '&' in -ObsDir exits 0 (got $ecBatInstall)"
    Assert-True (Test-Path -LiteralPath (Join-Path $fakeAmp "obs-plugins\64bit\obs-color-correction.dll")) "install.bat installed DLL into path containing '&'"

    $batUnOut = & cmd.exe /c "`"$installBat`" -ObsDir `"$fakeAmp`" -Uninstall -NoPause" 2>&1 | Out-String
    $ecBatUn = $LASTEXITCODE
    Assert-True ($ecBatUn -eq 0) "install.bat -Uninstall with '&' in -ObsDir exits 0 (got $ecBatUn)"
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $fakeAmp "obs-plugins\64bit\obs-color-correction.dll"))) "install.bat -Uninstall removed DLL from path containing '&'"

    # 5. Invalid -ObsDir (missing bin\64bit\obs64.exe) fails cleanly
    $badObs = Join-Path $testRoot "not_obs"
    New-Item -ItemType Directory -Path $badObs -Force | Out-Null
    $null = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installPs1 -ObsDir $badObs 2>&1
    $ecBad = $LASTEXITCODE
    Assert-True ($ecBad -ne 0) "Invalid -ObsDir without bin\64bit\obs64.exe exits non-zero (got $ecBad)"

    Write-Host "`n=== Summary: $script:Failures failure(s) ===" -ForegroundColor $(if ($script:Failures -eq 0) { "Green" } else { "Red" })
    if ($script:Failures -ne 0) {
        Exit 1
    }
    Exit 0
} finally {
    Remove-Item -LiteralPath $testRoot -Recurse -Force -ErrorAction SilentlyContinue
}
