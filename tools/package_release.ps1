[CmdletBinding()]
param(
    [string]$SourceDir = "",
    [string]$BuildDir = "",
    [string]$OutputDir = "",
    [string]$Msys2Bin = "",
    [switch]$Build,
    [switch]$Verify,
    [switch]$VerifyWindow
)

$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ([string]::IsNullOrWhiteSpace($SourceDir)) { $SourceDir = $repo }
if ([string]::IsNullOrWhiteSpace($BuildDir)) { $BuildDir = Join-Path $SourceDir "build-release" }
if ([string]::IsNullOrWhiteSpace($OutputDir)) { $OutputDir = Join-Path $SourceDir "release" }

$SourceDir = (Resolve-Path $SourceDir).Path

if ($Build) {
    Push-Location $SourceDir
    try {
        & cmake --preset release
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }
        & cmake --build --preset release
        if ($LASTEXITCODE -ne 0) { throw "CMake build failed" }
    } finally {
        Pop-Location
    }
}

$BuildDir = (Resolve-Path $BuildDir).Path
$OutputDir = [System.IO.Path]::GetFullPath($OutputDir)
$executables = @("landwar.exe", "map_editor.exe")
$data = Join-Path $SourceDir "data"

foreach ($executable in $executables) {
    $path = Join-Path $BuildDir $executable
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Release executable not found: $path (build first or pass -Build)"
    }
}

if (Test-Path -LiteralPath $OutputDir) {
    Remove-Item -LiteralPath $OutputDir -Recurse -Force
}
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null

function Copy-RequiredFile([string]$relativePath) {
    $source = Join-Path $SourceDir $relativePath
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
        throw "Required release file is missing: $relativePath"
    }
    $destination = Join-Path $OutputDir $relativePath
    $parent = Split-Path -Parent $destination
    New-Item -ItemType Directory -Path $parent -Force | Out-Null
    Copy-Item -LiteralPath $source -Destination $destination -Force
}

foreach ($executable in $executables) {
    Copy-Item -LiteralPath (Join-Path $BuildDir $executable) -Destination (Join-Path $OutputDir $executable) -Force
}
Copy-RequiredFile "README.md"
Copy-RequiredFile "LICENSE"
Copy-RequiredFile "THIRD_PARTY.md"
Copy-RequiredFile "ASSET-LICENSES.md"
Copy-RequiredFile "CHANGELOG.md"
Copy-RequiredFile "运行说明.md"
Copy-RequiredFile "地图编辑器说明.md"

$configFiles = @(
    "config.jsonc", "render.jsonc", "techs.jsonc", "factions.jsonc", "weapons.jsonc",
    "buildings.jsonc", "units.jsonc", "texts.jsonc",
    "techs.csv", "factions.csv", "weapons.csv", "buildings.csv", "units.csv", "texts.csv",
    "city_shapes.jsonc", "city_icon_fits.jsonc"
)
foreach ($file in $configFiles) {
    Copy-RequiredFile (Join-Path "data" $file)
}
Copy-RequiredFile "data\tiling_specs_regular.json"
Copy-RequiredFile "data\tiling_specs_arch.json"
Copy-RequiredFile "data\tiling_specs_laves.json"
$defaultDir = Join-Path $OutputDir "data\default"
New-Item -ItemType Directory -Path $defaultDir -Force | Out-Null
foreach ($file in $configFiles) {
    Copy-Item -LiteralPath (Join-Path $data $file) -Destination (Join-Path $defaultDir $file) -Force
}
foreach ($entry in @(@{ Dir = "maps"; Filter = "*.landmap" },
                      @{ Dir = "scenarios"; Filter = "*.jsonc" },
                      @{ Dir = "levels"; Filter = "*.jsonc" })) {
    $contentDir = Join-Path $data $entry.Dir
    New-Item -ItemType Directory -Path (Join-Path $OutputDir (Join-Path "data" $entry.Dir)) -Force | Out-Null
    foreach ($file in Get-ChildItem -LiteralPath $contentDir -Filter $entry.Filter -File -Recurse) {
        Copy-RequiredFile $file.FullName.Substring($SourceDir.Length + 1)
        if ($entry.Dir -eq "levels") {
            # 保留字符串字面量，移除 PowerShell 5.1 的 JSON 解析器不接受的注释。
            $jsonc = [IO.File]::ReadAllText($file.FullName)
            $json = [regex]::Replace($jsonc, '("(?:\\.|[^"\\])*")|//[^\r\n]*|/\*[\s\S]*?\*/', '$1')
            $cover = ($json | ConvertFrom-Json).cover
            if ($cover) {
                $coverPath = [IO.Path]::GetFullPath((Join-Path $data $cover))
                if ([IO.Path]::IsPathRooted($cover) -or
                    -not $coverPath.StartsWith($data + "\", [StringComparison]::OrdinalIgnoreCase)) {
                    throw "Level cover outside data directory: $($file.FullName) -> $cover"
                }
                Copy-RequiredFile $coverPath.Substring($SourceDir.Length + 1)
            }
        }
    }
}
$schemaFiles = @(
    "config.schema.json", "render.schema.json", "techs.schema.json", "factions.schema.json",
    "weapons.schema.json", "buildings.schema.json", "units.schema.json", "texts.schema.json",
    "city_shapes.schema.json", "city_icon_fits.schema.json"
)
foreach ($file in $schemaFiles) {
    Copy-RequiredFile (Join-Path "data" (Join-Path "schema" $file))
}

$imageFiles = @("army_base.png", "ring.png", "arrow.png", "arrow2.png")
foreach ($file in $imageFiles) {
    Copy-RequiredFile (Join-Path "data" $file)
}
# 贴图子目录整体复制（tower/ = 城市等级塔与首都；building/ = 建筑与 ❌ 覆盖图）。
foreach ($sub in @("tower", "building")) {
    Get-ChildItem -LiteralPath (Join-Path $data $sub) -Filter "*.png" -File | ForEach-Object {
        $destination = Join-Path $OutputDir (Join-Path "data" (Join-Path $sub $_.Name))
        New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null
        Copy-Item -LiteralPath $_.FullName -Destination $destination -Force
    }
}

$launcher = "@echo off`r`nchcp 65001 >nul`r`ncd /d `"%~dp0`"`r`n`"%~dp0landwar.exe`"`r`n"
Set-Content -LiteralPath (Join-Path $OutputDir "运行游戏.bat") -Value $launcher -Encoding ASCII
if ([string]::IsNullOrWhiteSpace($Msys2Bin)) {
    throw "Pass -Msys2Bin pointing to the MSYS2 UCRT64 bin directory to copy DLL dependencies"
}
$Msys2Bin = (Resolve-Path $Msys2Bin).Path
$objdump = Join-Path $Msys2Bin "objdump.exe"
if (-not (Test-Path -LiteralPath $objdump -PathType Leaf)) {
    throw "objdump.exe not found under $Msys2Bin"
}

$systemDll = '(?i)^(api-ms-win|KERNEL32|USER32|SHELL32|ADVAPI32|GDI32|IMM32|OLE32|OLEAUT32|SETUPAPI|VERSION|WINMM|NTDLL|SHLWAPI|MSIMG32|COMDLG32|bcrypt|secur32|ucrtbase|VCRUNTIME)[^\\/]*\.dll$'
$seen = @{}
$queue = [System.Collections.Generic.Queue[string]]::new()
foreach ($executable in $executables) {
    $queue.Enqueue((Join-Path $BuildDir $executable))
}
while ($queue.Count -gt 0) {
    $binary = $queue.Dequeue()
    $lines = @(& $objdump -p $binary | Where-Object { $_ -match "DLL Name:" })
    if ($LASTEXITCODE -ne 0) { throw "objdump failed for $binary" }
    foreach ($line in $lines) {
        $dll = (($line -replace ".*DLL Name:\s*", "").Trim())
        if ([string]::IsNullOrWhiteSpace($dll) -or $dll -match $systemDll) { continue }
        $key = $dll.ToLowerInvariant()
        if ($seen.ContainsKey($key)) { continue }
        $seen[$key] = $true
        $sourceDll = Join-Path $Msys2Bin $dll
        if (-not (Test-Path -LiteralPath $sourceDll -PathType Leaf)) {
            throw "Third-party DLL dependency not found in $Msys2Bin`: $dll"
        }
        Copy-Item -LiteralPath $sourceDll -Destination (Join-Path $OutputDir $dll) -Force
        $queue.Enqueue($sourceDll)
    }
}

$runtimeData = Join-Path $OutputDir "userdata"
if ($Verify -or $VerifyWindow) {
    New-Item -ItemType Directory -Path (Join-Path $runtimeData "maps") -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $runtimeData "screenshots") -Force | Out-Null
}

if ($Verify) {
    Push-Location $OutputDir
    try {
        if (-not (Test-Path -LiteralPath (Join-Path $OutputDir "map_editor.exe") -PathType Leaf)) {
            throw "Map editor executable is missing from release package"
        }
        & .\landwar.exe --validate-config
        $configExit = $LASTEXITCODE
        & .\landwar.exe --headless --seed 42 --ticks 100 --summary
        $headlessExit = $LASTEXITCODE
        & .\landwar.exe --headless --level frontline --ticks 1 --summary
        $campaignExit = $LASTEXITCODE
        $probe = Join-Path $OutputDir "userdata\write-probe.tmp"
        [System.IO.File]::WriteAllText($probe, "ok")
        Remove-Item -LiteralPath $probe -Force
        if ($configExit -ne 0 -or $headlessExit -ne 0 -or $campaignExit -ne 0) {
            throw "Release verification failed: config=$configExit headless=$headlessExit campaign=$campaignExit"
        }
    } finally {
        Pop-Location
    }
}

if ($VerifyWindow) {
    $screenshot = Join-Path $OutputDir "userdata\screenshots\release-verify.png"
    if (Test-Path -LiteralPath $screenshot) { Remove-Item -LiteralPath $screenshot -Force }
    Push-Location $OutputDir
    try {
        & .\landwar.exe --screenshot $screenshot --ticks 100 --speed 1000
        $screenshotMissing = -not (Test-Path -LiteralPath $screenshot -PathType Leaf)
        $screenshotEmpty = $screenshotMissing -or (Get-Item -LiteralPath $screenshot).Length -le 0
        if ($LASTEXITCODE -ne 0 -or $screenshotEmpty) {
            throw "Window screenshot verification failed"
        }
    } finally {
        Pop-Location
    }
}

# userdata/ contains only runtime-generated files. Keep the release archive clean;
# the application recreates these directories on startup when needed.
if (Test-Path -LiteralPath $runtimeData) {
    Remove-Item -LiteralPath $runtimeData -Recurse -Force
}

Write-Output "Release package created: $OutputDir"
