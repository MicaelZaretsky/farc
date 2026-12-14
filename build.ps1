param(
    [switch]$RebuildLibs,
    [string]$Gcc = '',
    [string]$Ar = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

function Test-MinGwGcc([string]$Path) {
    if (!$Path -or !(Test-Path $Path)) { return $false }
    try {
        $target = (& $Path -dumpmachine 2>$null)
        return ($target -match 'mingw')
    } catch {
        return $false
    }
}

function Resolve-MinGwGcc([string]$Explicit) {
    if ($Explicit) {
        if (!(Test-Path $Explicit)) { throw "Explicit -Gcc not found: $Explicit" }
        return $Explicit
    }
    $candidates = @()
    if ($env:W64DEVKIT_HOME) { $candidates += (Join-Path $env:W64DEVKIT_HOME 'bin\gcc.exe') }
    $candidates += @(
        'C:\w64devkit\bin\gcc.exe',
        (Join-Path $env:USERPROFILE 'w64devkit\bin\gcc.exe')
    )
    foreach ($cmd in (Get-Command gcc.exe -All -ErrorAction SilentlyContinue)) {
        $candidates += $cmd.Source
    }
    $candidates += @(
        'C:\msys64\mingw64\bin\gcc.exe',
        'C:\msys64\ucrt64\bin\gcc.exe'
    )
    foreach ($c in ($candidates | Select-Object -Unique)) {
        if (Test-MinGwGcc $c) { return $c }
    }
    throw "Could not find a MinGW-w64 gcc.exe (Cygwin GCC is skipped to avoid cygwin1.dll). Install w64devkit/MSYS2 MinGW-w64, set W64DEVKIT_HOME, or pass -Gcc."
}

$gcc = Resolve-MinGwGcc $Gcc
if ($Ar) {
    $ar = $Ar
} else {
    $siblingAr = Join-Path (Split-Path -Parent $gcc) 'ar.exe'
    if (Test-Path $siblingAr) { $ar = $siblingAr } else { $ar = (Get-Command ar.exe -ErrorAction Stop).Source }
}
Write-Host "Using MinGW-w64 GCC: $gcc"
$obj  = Join-Path $root 'build\obj'
New-Item -ItemType Directory -Force -Path $obj | Out-Null

$libDeflateA = Join-Path $root 'build\libdeflate.a'
$libZstdA    = Join-Path $root 'build\libzstd.a'

if ($RebuildLibs -or !(Test-Path $libDeflateA)) {
    Write-Host "Building libdeflate.a (-O3 hot kernels)..."
    $ldSrc = @(
        "$root\third_party\libdeflate\lib\deflate_compress.c",
        "$root\third_party\libdeflate\lib\deflate_decompress.c",
        "$root\third_party\libdeflate\lib\gzip_compress.c",
        "$root\third_party\libdeflate\lib\gzip_decompress.c",
        "$root\third_party\libdeflate\lib\crc32.c",
        "$root\third_party\libdeflate\lib\utils.c",
        "$root\third_party\libdeflate\lib\x86\cpu_features.c"
    )
    $ldObjs = @()
    foreach ($f in $ldSrc) {
        $base = [IO.Path]::GetFileNameWithoutExtension($f)
        $o = Join-Path $obj ("ld_" + $base + ".o")
        $opt = if ($base -in @('utils','cpu_features')) { '-Os' } else { '-O3' }
        & $gcc $opt -ffunction-sections -fdata-sections -DNDEBUG -I"$root\third_party\libdeflate" -c $f -o $o
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling $f" }
        $ldObjs += $o
    }
    if (Test-Path $libDeflateA) { Remove-Item $libDeflateA }
    & $ar rcs $libDeflateA @ldObjs
    if ($LASTEXITCODE -ne 0) { throw "ar failed for libdeflate" }
}

if ($RebuildLibs -or !(Test-Path $libZstdA)) {
    Write-Host "Building FULL libzstd.a (all levels 1..19 + LDM + runtime BMI2, -O3 hot / -Os high-level)..."
    $zstdHot = @(
        'zstd_fast', 'zstd_double_fast', 'zstd_ldm', 'zstd_decompress_block',
        'huf_compress', 'huf_decompress', 'fse_compress', 'fse_decompress',
        'zstd_compress_literals', 'zstd_compress_sequences', 'xxhash'
    )
    $zstdBmi2 = @('zstd_decompress_block', 'huf_decompress', 'zstd_compress_sequences')
    $zstdSrc = Get-ChildItem "$root\third_party\zstd\lib\common", "$root\third_party\zstd\lib\compress", "$root\third_party\zstd\lib\decompress" -Filter *.c | Select-Object -ExpandProperty FullName
    $zstdObjs = @()
    foreach ($f in $zstdSrc) {
        $base = [IO.Path]::GetFileNameWithoutExtension($f)
        $o = Join-Path $obj ("zstd_" + $base + ".o")
        $opt = if ($base -in $zstdHot) { '-O3' } else { '-Os' }
        $bmi2 = if ($base -in $zstdBmi2) { '-DDYNAMIC_BMI2=1' } else { '-DDYNAMIC_BMI2=0' }
        & $gcc $opt -ffunction-sections -fdata-sections -DNDEBUG `
            -DZSTD_MULTITHREAD -DZSTD_LEGACY_SUPPORT=0 -DZSTD_DISABLE_ASM $bmi2 `
            -DZSTD_NO_UNUSED_FUNCTIONS -DZSTD_STRIP_ERROR_STRINGS -DZSTD_NO_TRACE `
            -I"$root\third_party\zstd\lib" -I"$root\third_party\zstd\lib\common" -c $f -o $o
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling $f" }
        $zstdObjs += $o
    }
    if (Test-Path $libZstdA) { Remove-Item $libZstdA }
    & $ar rcs $libZstdA @zstdObjs
    if ($LASTEXITCODE -ne 0) { throw "ar failed for libzstd" }
}

Write-Host "Building farc.exe..."
$appSrc = @(
    "$root\src\win_fs.c",
    "$root\src\sha256.c",
    "$root\src\gz_stream.c",
    "$root\src\zip_engine.c",
    "$root\src\tarzst_engine.c",
    "$root\src\main.c"
)
$appObjs = @()
foreach ($f in $appSrc) {
    $base = [IO.Path]::GetFileNameWithoutExtension($f)
    $o = Join-Path $obj ("app_" + $base + ".o")
    $opt = if ($base -in @('gz_stream', 'sha256')) { '-O3' } else { '-Os' }
    & $gcc -std=c11 $opt -Wall -Wextra -DNDEBUG -ffunction-sections -fdata-sections `
        -I"$root\src" -I"$root\third_party\libdeflate" -I"$root\third_party\zstd\lib" `
        -c $f -o $o
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling $f" }
    $appObjs += $o
}

$exe = Join-Path $root 'farc.exe'
& $gcc -s '-Wl,--gc-sections' '-Wl,--as-needed' @appObjs $libDeflateA $libZstdA -lshell32 -o $exe
if ($LASTEXITCODE -ne 0) { throw "Link failed" }

$info = Get-Item $exe
Write-Host ("Built {0}: {1:N0} bytes ({2:F1} KB)" -f $info.FullName, $info.Length, ($info.Length / 1024.0))
