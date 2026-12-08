param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",
    [switch]$SkipTests,
    [switch]$ExcludeFirmware,
    [switch]$CleanReleaseDir,
    [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $Root "out"
}

function Find-CMake {
    $cmd = Get-Command cmake -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($vsPath) {
            $bundled = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
            if (Test-Path $bundled) { return $bundled }
        }
    }
    return $null
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "Visual Studio Build Tools not found (missing $vswhere)."
}

$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    throw "Visual Studio C++ x86/x64 build tools (Microsoft.VisualStudio.Component.VC.Tools.x86.x64) are not installed."
}
$vsVersion = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion
$vsMajor = if ($vsVersion -match '^(\d+)\.') { [int]$Matches[1] } else { 0 }
$vsGenerator = switch ($vsMajor) {
    18 { "Visual Studio 18 2026" }
    17 { "Visual Studio 17 2022" }
    16 { "Visual Studio 16 2019" }
    default { "" }
}

$cmake = Find-CMake
if (-not $cmake) {
    throw "cmake.exe not found in PATH or Visual Studio installation."
}

$ctest = Join-Path (Split-Path -Parent $cmake) "ctest.exe"
Write-Host "Using VS:    $vsPath ($vsVersion)"
Write-Host "Using Gen:   $(if ($vsGenerator) { $vsGenerator } else { '(CMake default)' })"
Write-Host "Using CMake: $cmake"

if ($CleanReleaseDir -and (Test-Path $OutDir)) {
    Remove-Item -Path $OutDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$fwDir = Join-Path $Root "firmware"

$targets = @(
    @{ Arch = "x64"; CMakeArch = "x64"; Installer = "ON" },
    @{ Arch = "x86"; CMakeArch = "Win32"; Installer = "OFF" }
)

foreach ($t in $targets) {
    $buildDir = Join-Path $Root "build\$($t.Arch)"
    $outDist  = Join-Path $OutDir $t.Arch

    Write-Host "`n=== Configuring $($t.Arch) ($Configuration) ==="
    $cmakeArgs = @("-S", $Root, "-B", $buildDir)
    if ($vsGenerator) {
        $cmakeArgs += @("-G", $vsGenerator)
    }
    $cmakeArgs += @("-A", $t.CMakeArch, "-DBUILD_DRIVER_INSTALLER=$($t.Installer)", "-DBUILD_TESTS=ON")
    & $cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed for $($t.Arch)" }

    Write-Host "`n=== Building $($t.Arch) ($Configuration) ==="
    & $cmake --build $buildDir --config $Configuration --parallel
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed for $($t.Arch)" }

    if (-not $SkipTests -and (Test-Path $ctest)) {
        Write-Host "`n=== Running CTest ($($t.Arch)) ==="
        & $ctest --test-dir $buildDir -C $Configuration --output-on-failure
        if ($LASTEXITCODE -ne 0) { throw "Tests failed for $($t.Arch)" }
    }

    # Stage architecture-specific binaries to $OutDir\<arch>\
    New-Item -ItemType Directory -Force -Path $outDist | Out-Null
    $binDir = Join-Path $buildDir "bin"
    Copy-Item (Join-Path $binDir "BonDriver_XboxOne_ISDBC.dll") $outDist -Force
    Copy-Item (Join-Path $binDir "xbox-isdbc-scan.exe") $outDist -Force

    if ($t.Installer -eq "ON" -and (Test-Path (Join-Path $binDir "xbox-isdbc-driver.exe"))) {
        Copy-Item (Join-Path $binDir "xbox-isdbc-driver.exe") $OutDir -Force
        Copy-Item (Join-Path $Root "driver\install.bat") $OutDir -Force
        Copy-Item (Join-Path $Root "driver\uninstall.bat") $OutDir -Force
        Remove-Item (Join-Path $outDist "xbox-isdbc-driver-install.exe") -ErrorAction SilentlyContinue
    }

    if (-not $CleanReleaseDir -and -not $ExcludeFirmware -and (Test-Path $fwDir)) {
        $fwFiles = Get-ChildItem -Path $fwDir -Filter "*.fw" -ErrorAction SilentlyContinue
        if ($fwFiles) {
            Copy-Item $fwFiles.FullName $outDist -Force
        }
    }
}

# Stage shared files to $OutDir\
Copy-Item (Join-Path $Root "config\BonDriver_XboxOne_ISDBC.sample.ini") (Join-Path $OutDir "BonDriver_XboxOne_ISDBC.sample.ini") -Force
Copy-Item (Join-Path $Root "driver\xbox_one_tuner_winusb.inf") $OutDir -Force
Copy-Item (Join-Path $Root "README.md") $OutDir -Force
Copy-Item (Join-Path $Root "LICENSE") $OutDir -Force
Copy-Item (Join-Path $Root "NOTICE.md") $OutDir -Force
Copy-Item (Join-Path $Root "COPYING.LGPL-3.0") $OutDir -Force
Copy-Item (Join-Path $Root "COPYING.GPL-3.0") $OutDir -Force

if ($CleanReleaseDir) {
    $leakedFw = Get-ChildItem -Path $OutDir -Recurse -Filter "*.fw" -ErrorAction SilentlyContinue
    if ($leakedFw) {
        throw "Clean release directory unexpectedly contains firmware files: $($leakedFw.FullName -join ', ')"
    }
} elseif ($ExcludeFirmware) {
    $existingFw = Get-ChildItem -Path $OutDir -Recurse -Filter "*.fw" -ErrorAction SilentlyContinue
    if ($existingFw) {
        Write-Warning "Existing .fw file(s) remain under $OutDir despite -ExcludeFirmware. Pass -CleanReleaseDir -OutDir <dir> for a firmware-free release folder."
    }
}

Write-Host "`nBuild complete! Staged artifacts in $OutDir (x64 and x86)"