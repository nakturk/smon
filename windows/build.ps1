<#
.SYNOPSIS
    Builds sMon for Windows (smon.exe), portable ZIP, and Inno Setup 6 installer.
#>

param(
    [switch]$SkipInstaller
)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RootDir = Split-Path -Parent $ScriptDir
$BuildDir = Join-Path $RootDir 'build-win'
$DistDir = Join-Path $RootDir 'dist'
$Version = '1.0.0'

New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null

# Ensure icon exists
$IcoPath = Join-Path $RootDir 'assets\smon.ico'
if (-not (Test-Path $IcoPath)) {
    Write-Host 'Generating Windows icon...'
    & python (Join-Path $ScriptDir 'generate_icon.py')
    if ($LASTEXITCODE -ne 0) { throw 'Icon generation failed.' }
}

$CommonCFlags = @(
    '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
    '-finput-charset=UTF-8', '-fexec-charset=UTF-8',
    '-DUNICODE', '-D_UNICODE', '-DWIN32_LEAN_AND_MEAN'
)

$CommonCppFlags = @(
    '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
    '-fno-exceptions', '-fno-rtti',
    '-finput-charset=UTF-8', '-fexec-charset=UTF-8',
    '-DUNICODE', '-D_UNICODE'
)

$CSources = @(
    'src/theme.c',
    'src/config.c',
    'src/win/metrics_win.c',
    'src/win/window_win.c',
    'src/win/main_win.c'
)

$ObjectFiles = @()

# Compile Windows resource file
$RcSrc = Join-Path $RootDir 'src\win\smon.rc'
$RcObj = Join-Path $BuildDir 'smon.res.o'
Write-Host 'Compiling Windows resources...'
& windres -I (Join-Path $RootDir 'src\win') $RcSrc -O coff -o $RcObj
if ($LASTEXITCODE -ne 0) { throw 'windres failed.' }
$ObjectFiles += $RcObj

# Compile C translation units
foreach ($rel in $CSources) {
    $src = Join-Path $RootDir $rel
    $name = [System.IO.Path]::GetFileNameWithoutExtension($rel)
    $obj = Join-Path $BuildDir "$name.o"
    Write-Host "Compiling $rel..."
    & gcc @CommonCFlags -c $src -o $obj
    if ($LASTEXITCODE -ne 0) { throw "gcc failed on $rel" }
    $ObjectFiles += $obj
}

# Compile C++ Direct2D/DirectWrite/WIC renderer
$RenderSrc = Join-Path $RootDir 'src\win\render_win.cpp'
$RenderObj = Join-Path $BuildDir 'render_win.o'
Write-Host 'Compiling src/win/render_win.cpp...'
& g++ @CommonCppFlags -c $RenderSrc -o $RenderObj
if ($LASTEXITCODE -ne 0) { throw 'g++ failed on render_win.cpp' }
$ObjectFiles += $RenderObj

# Link standalone Windows GUI executable
$ExePath = Join-Path $BuildDir 'smon.exe'
$LinkLibs = @(
    '-ld2d1', '-ldwrite', '-lwindowscodecs',
    '-lpdh', '-liphlpapi', '-lpowrprof', '-ldxgi', '-lpsapi',
    '-lole32', '-luuid', '-lcomctl32', '-lgdi32', '-luser32',
    '-lshell32', '-ladvapi32', '-lshlwapi', '-lm'
)

Write-Host 'Linking build-win/smon.exe...'
& g++ @ObjectFiles -o $ExePath -mwindows -municode -static-libgcc -static-libstdc++ -s @LinkLibs
if ($LASTEXITCODE -ne 0) { throw 'Linking smon.exe failed.' }

# Create portable ZIP package
$PortableStage = Join-Path $BuildDir 'portable-stage'
if (Test-Path $PortableStage) { Remove-Item -Recurse -Force $PortableStage }
New-Item -ItemType Directory -Force -Path $PortableStage | Out-Null
Copy-Item $ExePath (Join-Path $PortableStage 'smon.exe')
Copy-Item (Join-Path $RootDir 'README.md') (Join-Path $PortableStage 'README.md')

$ZipPath = Join-Path $DistDir "sMon-$Version-win64-portable.zip"
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
Compress-Archive -Path (Join-Path $PortableStage '*') -DestinationPath $ZipPath
Remove-Item -Recurse -Force $PortableStage
Write-Host "Created portable package: $ZipPath"

# Build Inno Setup 6 installer if available
if (-not $SkipInstaller) {
    $IsccCandidates = @(
        (Get-Command iscc -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -ErrorAction SilentlyContinue),
        (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'),
        'C:\Program Files (x86)\Inno Setup 6\ISCC.exe',
        'C:\Program Files\Inno Setup 6\ISCC.exe'
    ) | Where-Object { $_ -and (Test-Path $_) }

    $Iscc = $IsccCandidates | Select-Object -First 1
    if ($Iscc) {
        Write-Host "Building installer with $Iscc..."
        & $Iscc (Join-Path $ScriptDir 'smon.iss')
        if ($LASTEXITCODE -ne 0) { throw 'Inno Setup compilation failed.' }
        Write-Host "Created installer: $(Join-Path $DistDir "sMon-Setup-$Version-win64.exe")"
    } else {
        Write-Warning 'Inno Setup 6 (ISCC.exe) not found; skipping installer build.'
    }
}
