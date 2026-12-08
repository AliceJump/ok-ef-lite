param(
    [switch]$PackAssets,
    [switch]$Test
)

$ErrorActionPreference = "Stop"
$Root     = $PSScriptRoot
$BuildDir = Join-Path $Root "build"
$DistDir  = Join-Path $Root "dist"

New-Item -ItemType Directory -Path $BuildDir -Force | Out-Null
New-Item -ItemType Directory -Path $DistDir -Force | Out-Null

# Optional local machine toolchain overrides (gitignored build.local.ps1)
$VcVars    = $env:OKEF_VCVARS
$CvtresExe = $env:OKEF_CVTRES
$Py        = $env:OKEF_PYTHON

$LocalOverride = Join-Path $Root "build.local.ps1"
if (Test-Path $LocalOverride) {
    . $LocalOverride
}

function Resolve-VsInstallPath {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $p = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($p -and (Test-Path $p)) { return ($p | Select-Object -First 1).Trim() }
    }
    foreach ($edition in @("Enterprise", "Professional", "Community", "BuildTools")) {
        foreach ($base in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
            if (-not $base) { continue }
            $cand = Join-Path $base "Microsoft Visual Studio\2022\$edition"
            if (Test-Path (Join-Path $cand "VC\Auxiliary\Build\vcvars64.bat")) { return $cand }
        }
    }
    return $null
}

$VsInstall = $null
if (-not $VcVars -or -not (Test-Path $VcVars)) {
    $VsInstall = Resolve-VsInstallPath
    if ($VsInstall) {
        $VcVars = Join-Path $VsInstall "VC\Auxiliary\Build\vcvars64.bat"
    }
}
if (-not $VcVars -or -not (Test-Path $VcVars)) {
    throw "Could not locate MSVC vcvars64.bat. Install Visual Studio 2022 C++ Build Tools or set `$env:OKEF_VCVARS / build.local.ps1."
}

if (-not $CvtresExe -or -not (Test-Path $CvtresExe)) {
    if (-not $VsInstall) { $VsInstall = Resolve-VsInstallPath }
    if ($VsInstall) {
        $foundCvt = Get-ChildItem -Path (Join-Path $VsInstall "VC\Tools\MSVC") -Filter "cvtres.exe" -Recurse -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match "Hostx64\\x64\\cvtres\.exe$" } |
            Sort-Object FullName -Descending |
            Select-Object -First 1
        if ($foundCvt) { $CvtresExe = $foundCvt.FullName }
    }
    if (-not $CvtresExe) {
        $cmdCvt = Get-Command cvtres.exe -ErrorAction SilentlyContinue
        if ($cmdCvt) { $CvtresExe = $cmdCvt.Source }
    }
}
if (-not $CvtresExe -or -not (Test-Path $CvtresExe)) {
    throw "Could not locate cvtres.exe. Set `$env:OKEF_CVTRES or configure build.local.ps1."
}

if ($PackAssets -or -not (Test-Path (Join-Path $DistDir "okef.pak"))) {
    if (-not $Py -or -not (Test-Path $Py)) {
        $pyCmd = Get-Command python -ErrorAction SilentlyContinue
        if ($pyCmd) { $Py = $pyCmd.Source }
    }
    if (-not $Py) {
        throw "Python is required when -PackAssets is specified or dist/okef.pak is missing."
    }
    Write-Host "[1/4] Compiling hybrid Q4/Q8 lossless .oknn models & packing pure-user okef.pak..." -ForegroundColor Cyan
    & $Py (Join-Path $Root "tools\compile_oknn.py")
    if ($LASTEXITCODE -ne 0) { throw "compile_oknn.py failed" }
    & $Py (Join-Path $Root "tools\pack_okef.py")
    if ($LASTEXITCODE -ne 0) { throw "pack_okef.py failed" }
}

$ResFile = Join-Path $BuildDir "okef.res"
$ResObj  = Join-Path $BuildDir "okef_res.obj"

Write-Host "[2/4] Generating Win32 PerMonitorV2 + UTF-8 manifest & icon COFF object..." -ForegroundColor Cyan
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Root "tools\gen_res.ps1") `
    -OutResPath $ResFile -OutObjPath $ResObj -CvtresExe $CvtresExe
if ($LASTEXITCODE -ne 0) { throw "gen_res.ps1 failed" }

$HotSources = @(
    "src\core\pak_archive.cpp",
    "src\vision\vision_avx2.cpp",
    "src\infer\oknn_engine.cpp",
    "src\infer\ai_perception.cpp"
)

$SizeSources = @(
    "src\core\json_val.cpp",
    "src\core\rotation_ast.cpp",
    "src\core\config_store.cpp",
    "src\platform\win32_device.cpp",
    "src\runtime\task_context.cpp",
    "src\runtime\batch1_tasks.cpp",
    "src\runtime\combat_suite.cpp",
    "src\runtime\world_nav_tasks.cpp",
    "src\runtime\task_engine.cpp",
    "src\ui\d2d_context.cpp",
    "src\ui\aux_windows.cpp",
    "src\ui\main_window.cpp"
)

$CoreSources = $HotSources + $SizeSources

$SysLibs   = "user32.lib gdi32.lib shell32.lib ole32.lib comdlg32.lib shlwapi.lib windowscodecs.lib d3d11.lib d2d1.lib dwrite.lib dwmapi.lib winhttp.lib bcrypt.lib ws2_32.lib advapi32.lib"
$BaseFlags = "/nologo /MP /utf-8 /std:c++20 /EHsc /GR- /W4 /wd4100 /wd4324 /GF /Gy /Gw /GL /MT /arch:AVX2 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN"
$HotFlags  = "$BaseFlags /O2 /Oi"
$SizeFlags = "$BaseFlags /O1"

$HotArgs  = ($HotSources  | ForEach-Object { "`"$Root\$_`"" }) -join " "
$SizeArgs = ($SizeSources | ForEach-Object { "`"$Root\$_`"" }) -join " "
$MainCpp  = "`"$Root\src\main.cpp`""
$OutExe   = "`"$DistDir\ok-ef-lite.exe`""

$AllObjs = (@("main") + ($CoreSources | ForEach-Object { [System.IO.Path]::GetFileNameWithoutExtension($_) }) | ForEach-Object {
    "`"$BuildDir\$_.obj`""
}) -join " "

Write-Host "[3/4] Compiling ok-ef-lite.exe (C++20 / /GR- / Hybrid /O2+/O1 / AVX2 / LTCG / Static CRT / Zero-DLL)..." -ForegroundColor Cyan
$CmdLine = "call `"$VcVars`" && cl.exe /c $HotFlags $HotArgs /Fo`"$BuildDir\\`" && cl.exe /c $SizeFlags $MainCpp $SizeArgs /Fo`"$BuildDir\\`" && link.exe /NOLOGO /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO /SUBSYSTEM:WINDOWS /OUT:$OutExe $AllObjs `"$ResObj`" $SysLibs"
& cmd.exe /d /c $CmdLine
if ($LASTEXITCODE -ne 0) {
    throw "MSVC compilation of ok-ef-lite.exe failed (exit $LASTEXITCODE)"
}

$ExeItem = Get-Item (Join-Path $DistDir "ok-ef-lite.exe")
Write-Host ("  -> Built ok-ef-lite.exe: {0:N0} bytes ({1:N2} KB)" -f $ExeItem.Length, ($ExeItem.Length / 1KB)) -ForegroundColor Green

if ($Test) {
    Write-Host "[4/4] Building & running okef_lite_tests.exe + headless UI preview verification..." -ForegroundColor Cyan
    $TestCpp = "`"$Root\tests\test_suite.cpp`""
    $TestExe = "`"$BuildDir\okef_lite_tests.exe`""
    $MainWinCpp = "`"$Root\src\ui\main_window.cpp`""
    $MainWinPrevObj = "`"$BuildDir\main_window_preview.obj`""
    $CoreObjs = ($CoreSources | Where-Object { $_ -ne "src\ui\main_window.cpp" } | ForEach-Object {
        $stem = [System.IO.Path]::GetFileNameWithoutExtension($_)
        "`"$BuildDir\$stem.obj`""
    }) -join " "

    $TestCmd = "call `"$VcVars`" && cl.exe /c $SizeFlags /DOKEF_ENABLE_PREVIEW $MainWinCpp /Fo$MainWinPrevObj && cl.exe $HotFlags /DOKEF_ENABLE_PREVIEW $TestCpp $CoreObjs $MainWinPrevObj /Fo`"$BuildDir\test_suite.obj`" /Fe$TestExe /link /NOLOGO /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO /SUBSYSTEM:CONSOLE `"$ResObj`" $SysLibs"
    & cmd.exe /d /c $TestCmd
    if ($LASTEXITCODE -ne 0) {
        throw "MSVC compilation of okef_lite_tests.exe failed"
    }

    & (Join-Path $BuildDir "okef_lite_tests.exe")
    if ($LASTEXITCODE -ne 0) {
        throw "Unit tests failed"
    }

    & (Join-Path $DistDir "ok-ef-lite.exe") --self-test
    if ($LASTEXITCODE -ne 0) {
        throw "ok-ef-lite.exe --self-test failed"
    }
}
