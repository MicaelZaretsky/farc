param(
    [switch]$SkipTests,
    [switch]$SkipBench,
    [int]$Runs = 5
)

$ErrorActionPreference = 'Stop'
$root   = Split-Path -Parent $MyInvocation.MyCommand.Path
$farc   = Join-Path $root 'farc.exe'
$sevenz = 'C:\Program Files\7-Zip\7z.exe'
$rar    = 'C:\Program Files\WinRAR\Rar.exe'
$winrar = 'C:\Program Files\WinRAR\WinRAR.exe'
$bsdtar = 'C:\Windows\System32\tar.exe'

if (!(Test-Path $farc)) { throw "farc.exe not found! Run build.ps1 first." }

function Get-TreeHashMap([string]$Dir) {
    $base = (Resolve-Path $Dir).Path.TrimEnd('\')
    $map = @{}
    Get-ChildItem -Path $base -Recurse -Force | ForEach-Object {
        $rel = $_.FullName.Substring($base.Length + 1)
        if ($_.PSIsContainer) {
            $map["DIR:$rel"] = "DIR"
        } else {
            $h = (Get-FileHash -Path $_.FullName -Algorithm SHA256).Hash
            $map["FILE:$rel"] = "$($_.Length):$h"
        }
    }
    return $map
}

function Assert-TreeEqual([string]$ExpectedDir, [string]$ActualDir, [string]$Label) {
    $a = Get-TreeHashMap $ExpectedDir
    $b = Get-TreeHashMap $ActualDir
    if ($a.Count -ne $b.Count) {
        $onlyA = $a.Keys | Where-Object { !$b.ContainsKey($_) } | Select-Object -First 5
        $onlyB = $b.Keys | Where-Object { !$a.ContainsKey($_) } | Select-Object -First 5
        throw "[$Label] Entry count mismatch: expected $($a.Count), got $($b.Count). Missing: $($onlyA -join ', '); Extra: $($onlyB -join ', ')"
    }
    foreach ($k in $a.Keys) {
        if ($b[$k] -ne $a[$k]) {
            throw "[$Label] Content mismatch at '$k': expected $($a[$k]), got $($b[$k])"
        }
    }
    Write-Host "  [PASS] $Label ($($a.Count) entries, SHA-256 verified)" -ForegroundColor Green
}

function Invoke-WinRAR([string[]]$ArgsList, [string]$WorkingDir = $null) {
    $psi = @{ FilePath = $winrar; ArgumentList = $ArgsList; Wait = $true; PassThru = $true }
    if ($WorkingDir) { $psi.WorkingDirectory = $WorkingDir }
    $p = Start-Process @psi
    $global:LASTEXITCODE = $p.ExitCode
    return $p.ExitCode
}

function Measure-Cmd([scriptblock]$Action) {
    $global:LASTEXITCODE = 0
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    & $Action
    $sw.Stop()
    if ($LASTEXITCODE -ne 0) { throw "Command failed with exit code $LASTEXITCODE" }
    return $sw.Elapsed.TotalSeconds
}

# ==============================================================================
# PART 1: CORRECTNESS & INTEROPERABILITY TESTS
# ==============================================================================
if (!$SkipTests) {
    Write-Host "`n============================================================" -ForegroundColor Cyan
    Write-Host " PART 1: CORRECTNESS, EDGE-CASE & INTEROP TEST SUITE" -ForegroundColor Cyan
    Write-Host "============================================================" -ForegroundColor Cyan

    $work = Join-Path $root 'test_work'
    if (Test-Path $work) { Remove-Item -Recurse -Force $work }
    New-Item -ItemType Directory -Force -Path $work | Out-Null

    $src = Join-Path $work 'corpus'
    New-Item -ItemType Directory -Force -Path `
        "$src\Документы\Отчёт 2026",
        "$src\Папка с пробелами\Подпапка",
        "$src\пустая_папка\вложенная_пустая",
        "$src\many_small" | Out-Null

    # Edge-case files
    [IO.File]::WriteAllText("$src\Документы\Отчёт 2026\Привет мир.txt", "Привет, архиватор farc! Тест UTF-8 и кириллицы 2026.`n" * 200, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText("$src\Папка с пробелами\Подпапка\данные.json", '{"status":"ok","items":[1,2,3,4,5]}' * 500, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllBytes("$src\empty.txt", [byte[]]@())
    [IO.File]::WriteAllBytes("$src\tiny_1b.bin", [byte[]]@(42))
    [IO.File]::WriteAllBytes("$src\tiny_15b.bin", [Text.Encoding]::ASCII.GetBytes("0123456789abcde"))

    # Incompressible random binary (1 MB) -> triggers STORE fallback in ZIP
    $rng = [System.Random]::new(12345)
    $randBytes = New-Object byte[] (1024 * 1024)
    $rng.NextBytes($randBytes)
    [IO.File]::WriteAllBytes("$src\random_1mb.bin", $randBytes)

    # Large 12 MB compressible single file -> exercises parallel 1 MB Deflate chunks + CRC32 combine!
    $sb = [Text.StringBuilder]::new(12 * 1024 * 1024)
    for ($i = 0; $i -lt 120000; $i++) {
        [void]$sb.AppendFormat('{{"ts":"2026-12-08T10:00:{0:D2}Z","lvl":"INFO","req":{1},"msg":"Fast archiver parallel deflate chunk test"}}', ($i % 60), $i)
        [void]$sb.Append("`n")
    }
    [IO.File]::WriteAllText("$src\big_parallel_12mb.jsonl", $sb.ToString(), [Text.UTF8Encoding]::new($false))

    # 300 small files across nested dirs
    for ($i = 0; $i -lt 300; $i++) {
        $sub = "$src\many_small\d$($i % 10)"
        if (!(Test-Path $sub)) { New-Item -ItemType Directory -Force -Path $sub | Out-Null }
        [IO.File]::WriteAllText("$sub\file_$i.txt", "Small file #$i content repeated `n" * (($i % 25) + 1), [Text.UTF8Encoding]::new($false))
    }

    # 1. farc ZIP (Deflate) -> farc test & extract
    $z1 = "$work\farc_deflate.zip"
    & $farc a -q $z1 $src
    if ($LASTEXITCODE -ne 0) { throw "farc a zip failed" }
    & $farc t -q $z1
    if ($LASTEXITCODE -ne 0) { throw "farc t zip failed" }
    & $farc x -q $z1 -o "$work\out_farc_zip"
    if ($LASTEXITCODE -ne 0) { throw "farc x zip failed" }
    Assert-TreeEqual $src "$work\out_farc_zip\corpus" "farc ZIP Deflate -> farc extract"

    # 2. Interop: farc ZIP verified & extracted by 7-Zip!
    & $sevenz t $z1 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "7z t failed on farc ZIP!" }
    & $sevenz x -y -o"$work\out_7z_from_farc" $z1 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "7z x failed on farc ZIP!" }
    Assert-TreeEqual $src "$work\out_7z_from_farc\corpus" "farc ZIP -> 7-Zip test & extract"

    # 3. Interop: farc ZIP verified & extracted by WinRAR + Windows .NET Expand-Archive!
    if ((Invoke-WinRAR @('t', '-ibck', '-inul', $z1)) -ne 0) { throw "WinRAR.exe t failed on farc ZIP!" }
    New-Item -ItemType Directory -Force -Path "$work\out_winrar_from_farc" | Out-Null
    if ((Invoke-WinRAR @('x', '-y', '-ibck', '-inul', $z1, "$work\out_winrar_from_farc\")) -ne 0) { throw "WinRAR.exe x failed on farc ZIP!" }
    Assert-TreeEqual $src "$work\out_winrar_from_farc\corpus" "farc ZIP -> WinRAR 7.23 test & extract"

    Expand-Archive -Path $z1 -DestinationPath "$work\out_dotnet_from_farc" -Force
    Assert-TreeEqual $src "$work\out_dotnet_from_farc\corpus" "farc ZIP -> PowerShell/.NET Expand-Archive"

    # 4. Interop: 7-Zip creates ZIP -> farc extracts!
    $z7 = "$work\sevenz_created.zip"
    & $sevenz a -tzip $z7 $src | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "7z a zip failed" }
    & $farc x -q $z7 -o "$work\out_farc_from_7z"
    if ($LASTEXITCODE -ne 0) { throw "farc x failed on 7z ZIP!" }
    Assert-TreeEqual $src "$work\out_farc_from_7z\corpus" "7-Zip ZIP -> farc extract"

    # 5. Interop: WinRAR creates ZIP -> farc extracts!
    $zw = "$work\winrar_created.zip"
    if ((Invoke-WinRAR @('a', '-afzip', '-r', '-ibck', '-inul', $zw, 'corpus') $work) -ne 0) { throw "WinRAR a -afzip failed" }
    & $farc x -q $zw -o "$work\out_farc_from_winrar"
    if ($LASTEXITCODE -ne 0) { throw "farc x failed on WinRAR ZIP!" }
    Assert-TreeEqual $src "$work\out_farc_from_winrar\corpus" "WinRAR ZIP -> farc extract"

    # 6. farc ZIP with Zstd (method 93) -> farc test & extract + check WinRAR & 7-Zip
    $zz = "$work\farc_zstd.zip"
    & $farc a -q -m zstd $zz $src
    if ($LASTEXITCODE -ne 0) { throw "farc a -m zstd failed" }
    & $farc t -q $zz
    if ($LASTEXITCODE -ne 0) { throw "farc t zstd-zip failed" }
    & $farc x -q $zz -o "$work\out_farc_zstd_zip"
    if ($LASTEXITCODE -ne 0) { throw "farc x zstd-zip failed" }
    Assert-TreeEqual $src "$work\out_farc_zstd_zip\corpus" "farc ZIP (method 93 Zstd) -> farc extract"
    if ((Invoke-WinRAR @('t', '-ibck', '-inul', $zz)) -eq 0) {
        Write-Host "  [PASS] farc ZIP (method 93 Zstd) -> WinRAR 7.23 integrity check" -ForegroundColor Green
    } else {
        Write-Host "  [INFO] WinRAR did not accept ZIP method 93 (Zstd)" -ForegroundColor Yellow
    }

    # 7. farc .tar.zst -> farc test & extract + Windows tar.exe + 7-Zip + WinRAR interop
    $tz = "$work\farc_archive.tar.zst"
    & $farc a -q $tz $src
    if ($LASTEXITCODE -ne 0) { throw "farc a tar.zst failed" }
    & $farc t -q $tz
    if ($LASTEXITCODE -ne 0) { throw "farc t tar.zst failed" }
    & $farc x -q $tz -o "$work\out_farc_tarzst"
    if ($LASTEXITCODE -ne 0) { throw "farc x tar.zst failed" }
    Assert-TreeEqual $src "$work\out_farc_tarzst\corpus" "farc TAR.ZST -> farc extract"

    New-Item -ItemType Directory -Force -Path "$work\out_bsdtar_from_farc" | Out-Null
    & $bsdtar -xf $tz -C "$work\out_bsdtar_from_farc" 2>$null
    if ($LASTEXITCODE -eq 0) {
        Assert-TreeEqual $src "$work\out_bsdtar_from_farc\corpus" "farc TAR.ZST -> Windows tar.exe extract"
    } else {
        Write-Host "  [INFO] Windows bsdtar exited $LASTEXITCODE on .tar.zst" -ForegroundColor Yellow
    }
    if ((Invoke-WinRAR @('t', '-ibck', '-inul', $tz)) -eq 0) {
        Write-Host "  [PASS] farc TAR.ZST -> WinRAR 7.23 integrity check" -ForegroundColor Green
    }

    # 8. Single-file .zst roundtrip
    $sf = "$src\big_parallel_12mb.jsonl"
    $zsf = "$work\big_parallel_12mb.jsonl.zst"
    & $farc a -q $zsf $sf
    if ($LASTEXITCODE -ne 0) { throw "farc a .zst failed" }
    & $farc t -q $zsf
    if ($LASTEXITCODE -ne 0) { throw "farc t .zst failed" }
    & $farc x -q $zsf -o "$work\out_single_zst"
    if ($LASTEXITCODE -ne 0) { throw "farc x .zst failed" }
    $h1 = (Get-FileHash $sf -Algorithm SHA256).Hash
    $h2 = (Get-FileHash "$work\out_single_zst\big_parallel_12mb.jsonl" -Algorithm SHA256).Hash
    if ($h1 -ne $h2) { throw "Single-file .zst SHA-256 mismatch!" }
    Write-Host "  [PASS] farc single-file .zst roundtrip (SHA-256 verified)" -ForegroundColor Green

    # 9. Listing check (ZIP and TAR.ZST)
    $l1 = & $farc l $z1
    if ($LASTEXITCODE -ne 0 -or !($l1 -match 'Total: 325')) { throw "farc l zip failed" }
    $l2 = & $farc l $tz
    if ($LASTEXITCODE -ne 0 -or !($l2 -match 'Total: 325')) { throw "farc l tar.zst failed" }
    Write-Host "  [PASS] farc l (listing) for ZIP & TAR.ZST (325 entries)" -ForegroundColor Green

    # 10. Corruption detection (flip 1 byte inside compressed ZIP and TAR.ZST)
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $corruptZip = "$work\corrupt.zip"
    Copy-Item $z1 $corruptZip
    $zb = [IO.File]::ReadAllBytes($corruptZip)
    $zb[[int]($zb.Length / 2)] = $zb[[int]($zb.Length / 2)] -bxor 0xFF
    [IO.File]::WriteAllBytes($corruptZip, $zb)
    & $farc t -q $corruptZip 2>&1 | Out-Null
    $ecZip = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ecZip -eq 0) { throw "farc FAILED to detect corrupted ZIP!" }
    Write-Host "  [PASS] Corrupted ZIP detected and rejected (CRC32/Deflate check)" -ForegroundColor Green

    $ErrorActionPreference = 'Continue'
    $corruptTz = "$work\corrupt.tar.zst"
    Copy-Item $tz $corruptTz
    $tb = [IO.File]::ReadAllBytes($corruptTz)
    $tb[[int]($tb.Length / 2)] = $tb[[int]($tb.Length / 2)] -bxor 0xFF
    [IO.File]::WriteAllBytes($corruptTz, $tb)
    & $farc t -q $corruptTz 2>&1 | Out-Null
    $ecTz = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ecTz -eq 0) { throw "farc FAILED to detect corrupted TAR.ZST!" }
    Write-Host "  [PASS] Corrupted TAR.ZST detected and rejected (xxHash64 frame checksum)" -ForegroundColor Green

    # 11. Security tests: Zip-Slip ('../evil.txt'), NTFS ADS ('doc.txt:evil'), Win32 reserved device ('sub/NUL.txt')
    function New-CraftedZip([string]$OutPath, [string]$EntryName) {
        $nb = [Text.Encoding]::ASCII.GetBytes($EntryName)
        $ms = New-Object IO.MemoryStream
        $bw2 = New-Object IO.BinaryWriter($ms)
        $bw2.Write([uint32]0x04034B50); $bw2.Write([uint16]20); $bw2.Write([uint16]0); $bw2.Write([uint16]0)
        $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint32]0); $bw2.Write([uint32]0); $bw2.Write([uint32]0)
        $bw2.Write([uint16]$nb.Length); $bw2.Write([uint16]0); $bw2.Write($nb)
        $cdOff = [uint32]$ms.Position
        $bw2.Write([uint32]0x02014B50); $bw2.Write([uint16]20); $bw2.Write([uint16]20); $bw2.Write([uint16]0); $bw2.Write([uint16]0)
        $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint32]0); $bw2.Write([uint32]0); $bw2.Write([uint32]0)
        $bw2.Write([uint16]$nb.Length); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]0)
        $bw2.Write([uint32]0); $bw2.Write([uint32]0); $bw2.Write($nb)
        $cdSz = [uint32]($ms.Position - $cdOff)
        $bw2.Write([uint32]0x06054B50); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]1); $bw2.Write([uint16]1)
        $bw2.Write($cdSz); $bw2.Write($cdOff); $bw2.Write([uint16]0)
        [IO.File]::WriteAllBytes($OutPath, $ms.ToArray())
        $bw2.Dispose(); $ms.Dispose()
    }
    $jail = "$work\jail\sub"
    New-Item -ItemType Directory -Force -Path $jail | Out-Null

    $evilZip = "$work\evil_traversal.zip"
    New-CraftedZip $evilZip "../evil.txt"
    $ErrorActionPreference = 'Continue'
    & $farc x -q $evilZip -o $jail 2>&1 | Out-Null
    $ecEvil = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ecEvil -eq 0 -or (Test-Path "$work\jail\evil.txt")) {
        throw "farc FAILED path traversal security check!"
    }
    Write-Host "  [PASS] Zip-Slip path traversal ('../evil.txt') blocked safely" -ForegroundColor Green

    $adsZip = "$work\evil_ads.zip"
    New-CraftedZip $adsZip "doc.txt:evil"
    $ErrorActionPreference = 'Continue'
    & $farc x -q $adsZip -o $jail 2>&1 | Out-Null
    $ecAds = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ecAds -eq 0) { throw "farc FAILED NTFS ADS ':' rejection check!" }
    Write-Host "  [PASS] NTFS Alternate Data Stream ('doc.txt:evil') blocked safely" -ForegroundColor Green

    $devZip = "$work\evil_dev.zip"
    New-CraftedZip $devZip "sub/NUL.txt"
    $ErrorActionPreference = 'Continue'
    & $farc x -q $devZip -o $jail 2>&1 | Out-Null
    $ecDev = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ecDev -eq 0) { throw "farc FAILED Win32 reserved device name ('sub/NUL.txt') rejection check!" }
    Write-Host "  [PASS] Win32 reserved device name ('sub/NUL.txt') blocked safely" -ForegroundColor Green

    # 12. Official Seekable Zstd (.tar.zst & .zst) + Windows tar.exe & WinRAR interop!
    $stz = "$work\farc_seekable.tar.zst"
    $jSeek = (& $farc a --seekable --json $stz $src) | ConvertFrom-Json
    if (!$jSeek.ok -or !$jSeek.seekable) { throw "farc --seekable --json failed" }
    $jTest = (& $farc t --json $stz) | ConvertFrom-Json
    if (!$jTest.ok) { throw "farc t seekable tar.zst failed" }
    & $farc x -q $stz -o "$work\out_seek_farc"
    if ($LASTEXITCODE -ne 0) { throw "farc x seekable tar.zst failed" }
    Assert-TreeEqual $src "$work\out_seek_farc\corpus" "farc Seekable TAR.ZST -> parallel farc extract"

    New-Item -ItemType Directory -Force -Path "$work\out_seek_bsdtar" | Out-Null
    & $bsdtar -xf $stz -C "$work\out_seek_bsdtar"
    if ($LASTEXITCODE -ne 0) { throw "Windows tar.exe failed on Seekable TAR.ZST!" }
    Assert-TreeEqual $src "$work\out_seek_bsdtar\corpus" "farc Seekable TAR.ZST -> Windows tar.exe extract"

    if ((Invoke-WinRAR @('t', '-ibck', '-inul', $stz)) -ne 0) { throw "WinRAR failed on Seekable TAR.ZST!" }
    Write-Host "  [PASS] farc Seekable TAR.ZST -> WinRAR 7.23 integrity check" -ForegroundColor Green

    $szsf = "$work\big_seek.jsonl.zst"
    & $farc a -q --seekable $szsf $sf
    if ($LASTEXITCODE -ne 0) { throw "farc a --seekable .zst failed" }
    & $farc t -q $szsf
    if ($LASTEXITCODE -ne 0) { throw "farc t --seekable .zst failed" }
    & $farc x -q $szsf -o "$work\out_seek_single"
    if ($LASTEXITCODE -ne 0) { throw "farc x --seekable .zst failed" }
    if ((Get-FileHash $sf -Algorithm SHA256).Hash -ne (Get-FileHash "$work\out_seek_single\big_seek.jsonl" -Algorithm SHA256).Hash) {
        throw "Seekable .zst SHA-256 mismatch!"
    }
    Write-Host "  [PASS] farc Seekable single-file .zst roundtrip (parallel decode, SHA-256)" -ForegroundColor Green

    # 13. Full Zstd high-level check (-l 15 produces smaller archive than -l 1)
    $zl1  = "$work\lvl1.tar.zst"
    $zl15 = "$work\lvl15.tar.zst"
    & $farc a -q -l 1 $zl1 "$src\many_small"
    & $farc a -q -l 15 $zl15 "$src\many_small"
    if ((Get-Item $zl15).Length -ge (Get-Item $zl1).Length) {
        throw "Expected Zstd -l 15 to compress smaller than -l 1"
    }
    & $farc t -q $zl15
    if ($LASTEXITCODE -ne 0) { throw "farc t -l 15 failed" }
    Write-Host ("  [PASS] Full Zstd levels verified (-l 1: {0} B vs -l 15: {1} B)" -f (Get-Item $zl1).Length, (Get-Item $zl15).Length) -ForegroundColor Green

    # 14. Zero-unpack 'farc cat' with --lines & --json (ZIP, TAR.ZST, Seekable .ZST)
    $catZip = (& $farc cat --lines 1:3 --json $z1 "corpus/big_parallel_12mb.jsonl") | ConvertFrom-Json
    if (!$catZip.ok -or !($catZip.content -match '"req":0') -or !($catZip.content -match '"req":2') -or ($catZip.content -match '"req":3')) {
        throw "farc cat ZIP --lines 1:3 mismatch!"
    }
    $catTz = (& $farc cat --lines 2:3 --json $stz "corpus/big_parallel_12mb.jsonl") | ConvertFrom-Json
    if (!$catTz.ok -or !($catTz.content -match '"req":1') -or !($catTz.content -match '"req":2') -or ($catTz.content -match '"req":0')) {
        throw "farc cat Seekable TAR.ZST --lines 2:3 mismatch!"
    }
    $catZst = (& $farc cat --lines 5:6 --json $szsf) | ConvertFrom-Json
    if (!$catZst.ok -or !($catZst.content -match '"req":4') -or !($catZst.content -match '"req":5')) {
        throw "farc cat Seekable .ZST --lines 5:6 mismatch!"
    }
    Write-Host "  [PASS] Zero-unpack 'farc cat --lines --json' on ZIP, TAR.ZST, and .ZST" -ForegroundColor Green

    # 15. Zero-unpack parallel 'farc grep' with -i, --max, --json (ZIP, Seekable TAR.ZST, Seekable .ZST)
    $gZip = (& $farc grep -i --max 5 --json $z1 "PARALLEL DEFLATE") | ConvertFrom-Json
    if (!$gZip.ok -or $gZip.matches_found -ne 5 -or !$gZip.truncated) {
        throw "farc grep ZIP failed: $($gZip | ConvertTo-Json -Compress)"
    }
    $gTz = (& $farc grep --max 7 --json $stz "Small file #42") | ConvertFrom-Json
    if (!$gTz.ok -or $gTz.matches_found -ne 7 -or !$gTz.truncated) {
        throw "farc grep Seekable TAR.ZST failed"
    }
    $gZst = (& $farc grep --max 4 --json $szsf '\"req\":50000') | ConvertFrom-Json
    if (!$gZst.ok -or $gZst.matches_found -ne 1 -or $gZst.matches[0].line -ne 50001) {
        throw "farc grep Seekable .ZST line number check failed"
    }
    Write-Host "  [PASS] Zero-unpack parallel 'farc grep --json' on ZIP, TAR.ZST, and .ZST (exact line #50001)" -ForegroundColor Green

    # 16. --gitignore / --code + --dry-run --json + l --json --max
    $repo = "$work\sample_repo"
    New-Item -ItemType Directory -Force -Path "$repo\.git", "$repo\node_modules\pkg", "$repo\secrets", "$repo\src" | Out-Null
    [IO.File]::WriteAllText("$repo\.gitignore", "*.log`nsecrets/`n")
    [IO.File]::WriteAllText("$repo\.git\HEAD", "ref: refs/heads/main`n")
    [IO.File]::WriteAllText("$repo\node_modules\pkg\index.js", "module.exports = 1;")
    [IO.File]::WriteAllText("$repo\secrets\key.pem", "SECRET")
    [IO.File]::WriteAllText("$repo\debug.log", "noise")
    [IO.File]::WriteAllText("$repo\src\app.c", "int main(void){return 0;}")
    $dry = (& $farc a --code --dry-run --json "$work\repo_dry.zip" $repo) | ConvertFrom-Json
    if (!$dry.ok -or !$dry.dry_run -or (Test-Path "$work\repo_dry.zip") -or $dry.skipped_entries -lt 4) {
        throw "farc --code --dry-run --json failed"
    }
    & $farc a -q --code "$work\repo_clean.zip" $repo
    $lst = (& $farc l --json --max 10 "$work\repo_clean.zip") | ConvertFrom-Json
    $names = $lst.entries | ForEach-Object { $_.name }
    if (($names -join ',') -match 'node_modules|/\.git/|secrets|debug\.log') {
        throw "farc --code leaked ignored files: $($names -join ', ')"
    }
    if (!(($names -join ',') -match 'src/app\.c')) {
        throw "farc --code missed src/app.c!"
    }
    Write-Host "  [PASS] AI-agent '--code / --gitignore', '--dry-run --json', and 'l --json --max'" -ForegroundColor Green

    # 17. Fuzz-regression & malformed-archive hardening tests
    # 17a. ZIP64 EOCD locator offset overflow (z64_off = 2^64 - 56)
    $z64Ov = "$work\fuzz_z64_loc_overflow.zip"
    $ms = New-Object IO.MemoryStream; $bw2 = New-Object IO.BinaryWriter($ms)
    $bw2.Write([uint32]0x07064B50); $bw2.Write([uint32]0); $bw2.Write([uint64]([uint64]::MaxValue - 55)); $bw2.Write([uint32]1)
    $bw2.Write([uint32]0x06054B50); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]::MaxValue); $bw2.Write([uint16]::MaxValue)
    $bw2.Write([uint32]::MaxValue); $bw2.Write([uint32]::MaxValue); $bw2.Write([uint16]0)
    [IO.File]::WriteAllBytes($z64Ov, $ms.ToArray()); $bw2.Dispose(); $ms.Dispose()
    $ErrorActionPreference = 'Continue'
    & $farc l $z64Ov 2>&1 | Out-Null; $ec17a = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ec17a -ne 1) { throw "ZIP64 EOCD locator overflow expected clean exit 1, got $ec17a" }
    Write-Host "  [PASS] Malformed ZIP64 EOCD locator offset overflow rejected cleanly" -ForegroundColor Green

    # 17b. 98-byte ZIP64 entry-count bomb (50,000,000 claimed entries, cd_size = 0)
    $z64Bomb = "$work\fuzz_z64_count_bomb.zip"
    $ms = New-Object IO.MemoryStream; $bw2 = New-Object IO.BinaryWriter($ms)
    $bw2.Write([uint32]0x06064B50); $bw2.Write([uint64]44); $bw2.Write([uint16]45); $bw2.Write([uint16]45)
    $bw2.Write([uint32]0); $bw2.Write([uint32]0); $bw2.Write([uint64]50000000); $bw2.Write([uint64]50000000)
    $bw2.Write([uint64]0); $bw2.Write([uint64]0)
    $bw2.Write([uint32]0x07064B50); $bw2.Write([uint32]0); $bw2.Write([uint64]0); $bw2.Write([uint32]1)
    $bw2.Write([uint32]0x06054B50); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]::MaxValue); $bw2.Write([uint16]::MaxValue)
    $bw2.Write([uint32]::MaxValue); $bw2.Write([uint32]::MaxValue); $bw2.Write([uint16]0)
    [IO.File]::WriteAllBytes($z64Bomb, $ms.ToArray()); $bw2.Dispose(); $ms.Dispose()
    $ErrorActionPreference = 'Continue'
    $out17b = & $farc l $z64Bomb 2>&1; $ec17b = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ec17b -ne 0 -or !($out17b -match 'Total: 0 entries')) {
        throw "ZIP64 50M entry-count bomb failed: exit=$ec17b"
    }
    Write-Host "  [PASS] 98-byte ZIP64 50M entry-count OOM bomb clamped safely" -ForegroundColor Green

    # 17c. Truncated central directory (1 valid entry + 1 truncated CDH)
    $zTrunc = "$work\fuzz_trunc_cd.zip"
    $ms = New-Object IO.MemoryStream; $bw2 = New-Object IO.BinaryWriter($ms)
    $nm1 = [Text.Encoding]::ASCII.GetBytes('ok.txt')
    $bw2.Write([uint32]0x02014B50); $bw2.Write([uint16]20); $bw2.Write([uint16]20); $bw2.Write([uint16]0); $bw2.Write([uint16]0)
    $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint32]0); $bw2.Write([uint32]0); $bw2.Write([uint32]0)
    $bw2.Write([uint16]$nm1.Length); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]0)
    $bw2.Write([uint32]0); $bw2.Write([uint32]0); $bw2.Write($nm1)
    # Second CDH declares name_len = 500 with 0 trailing bytes
    $bw2.Write([uint32]0x02014B50); $bw2.Write([uint16]20); $bw2.Write([uint16]20); $bw2.Write([uint16]0); $bw2.Write([uint16]0)
    $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint32]0); $bw2.Write([uint32]0); $bw2.Write([uint32]0)
    $bw2.Write([uint16]500); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]0)
    $bw2.Write([uint32]0); $bw2.Write([uint32]0)
    $cdSzT = [uint32]$ms.Position
    $bw2.Write([uint32]0x06054B50); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]2); $bw2.Write([uint16]2)
    $bw2.Write($cdSzT); $bw2.Write([uint32]0); $bw2.Write([uint16]0)
    [IO.File]::WriteAllBytes($zTrunc, $ms.ToArray()); $bw2.Dispose(); $ms.Dispose()
    $ErrorActionPreference = 'Continue'
    & $farc l $zTrunc 2>&1 | Out-Null; $ec17c = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ec17c -ne 1) { throw "Truncated ZIP CD expected clean exit 1, got $ec17c" }
    Write-Host "  [PASS] Truncated ZIP central directory rejected cleanly" -ForegroundColor Green

    # 17d. Test-mode ZIP entry claiming 2 GB uncompressed (capped at 512 MB)
    $zTestCap = "$work\fuzz_test_cap.zip"
    $ms = New-Object IO.MemoryStream; $bw2 = New-Object IO.BinaryWriter($ms)
    $nm2 = [Text.Encoding]::ASCII.GetBytes('huge.bin')
    $bw2.Write([uint32]0x04034B50); $bw2.Write([uint16]20); $bw2.Write([uint16]0); $bw2.Write([uint16]8)
    $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint32]0); $bw2.Write([uint32]2); $bw2.Write([uint32]2147483648)
    $bw2.Write([uint16]$nm2.Length); $bw2.Write([uint16]0); $bw2.Write($nm2); $bw2.Write([byte]3); $bw2.Write([byte]0)
    $cdOffCap = [uint32]$ms.Position
    $bw2.Write([uint32]0x02014B50); $bw2.Write([uint16]20); $bw2.Write([uint16]20); $bw2.Write([uint16]0); $bw2.Write([uint16]8)
    $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint32]0); $bw2.Write([uint32]2); $bw2.Write([uint32]2147483648)
    $bw2.Write([uint16]$nm2.Length); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]0)
    $bw2.Write([uint32]0); $bw2.Write([uint32]0); $bw2.Write($nm2)
    $cdSzCap = [uint32]($ms.Position - $cdOffCap)
    $bw2.Write([uint32]0x06054B50); $bw2.Write([uint16]0); $bw2.Write([uint16]0); $bw2.Write([uint16]1); $bw2.Write([uint16]1)
    $bw2.Write($cdSzCap); $bw2.Write($cdOffCap); $bw2.Write([uint16]0)
    [IO.File]::WriteAllBytes($zTestCap, $ms.ToArray()); $bw2.Dispose(); $ms.Dispose()
    $ErrorActionPreference = 'Continue'
    $out17d = (& $farc t $zTestCap 2>&1 | Out-String); $ec17d = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ec17d -ne 1 -or !($out17d -match '512 MB in-memory test limit')) {
        throw "Test-mode 512 MB cap check failed: exit=$ec17d out=$out17d"
    }
    Write-Host "  [PASS] Test-mode ZIP 2 GB claim rejected by 512 MB in-memory cap" -ForegroundColor Green

    # 17e. Malformed PAX record lengths (2^64-5 wrap-around & short '1 ' / '00001 ' underflow)
    function New-CraftedPaxTarZst([string]$OutTarZst, [string]$PaxPayload) {
        $tarBytes = New-Object byte[] 2048
        $tn = [Text.Encoding]::ASCII.GetBytes('pax_fuzz')
        [Array]::Copy($tn, 0, $tarBytes, 0, $tn.Length)
        $pb = [Text.Encoding]::ASCII.GetBytes($PaxPayload)
        $oct = [Convert]::ToString($pb.Length, 8).PadLeft(11, '0')
        [Array]::Copy([Text.Encoding]::ASCII.GetBytes($oct), 0, $tarBytes, 124, 11)
        $tarBytes[156] = [byte][char]'x'
        [Array]::Copy([Text.Encoding]::ASCII.GetBytes('ustar'), 0, $tarBytes, 257, 5)
        for ($i = 148; $i -lt 156; $i++) { $tarBytes[$i] = 32 }
        $sum = 0; for ($i = 0; $i -lt 512; $i++) { $sum += $tarBytes[$i] }
        $chk = [Text.Encoding]::ASCII.GetBytes(([Convert]::ToString($sum, 8).PadLeft(6, '0')) + "`0 ")
        [Array]::Copy($chk, 0, $tarBytes, 148, 8)
        [Array]::Copy($pb, 0, $tarBytes, 512, $pb.Length)
        $rawTar = "$OutTarZst.raw.tar"
        $tmpZst = "$OutTarZst.raw.zst"
        [IO.File]::WriteAllBytes($rawTar, $tarBytes)
        & $farc a -q $tmpZst $rawTar
        if ($LASTEXITCODE -ne 0) { throw "Failed to pack crafted PAX tar" }
        Move-Item -Force $tmpZst $OutTarZst
        Remove-Item -Force $rawTar
    }
    $paxCases = @(
        "5 a=1`n18446744073709551611 path=x`n",
        "1 ",
        "00001 "
    )
    $pi = 0
    foreach ($pp in $paxCases) {
        $pi++
        $pFile = "$work\fuzz_pax_$pi.tar.zst"
        New-CraftedPaxTarZst $pFile $pp
        $ErrorActionPreference = 'Continue'
        & $farc l $pFile 2>&1 | Out-Null; $ecPax = $LASTEXITCODE
        $ErrorActionPreference = $prevEap
        if ($ecPax -ne 0) { throw "Malformed PAX case #$pi crashed or failed with exit=$ecPax" }
    }
    Write-Host "  [PASS] Malformed PAX record-length overflow & short-record underflow handled safely" -ForegroundColor Green

    # 18. Windows NTFS Hardening, Complex .gitignore, Case Collisions & Multithread Stress
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

    # 18a. Cyclic NTFS directory junction skipped safely during pack
    $cycDir = "$work\cyc_src"
    New-Item -ItemType Directory -Force -Path "$cycDir\real" | Out-Null
    [IO.File]::WriteAllText("$cycDir\real\ok.txt", "safe_payload")
    $cycJunc = "$cycDir\loop_back"
    cmd /c mklink /J "$cycJunc" "$cycDir" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mklink /J failed for cyclic junction test" }
    $cycZip = "$work\cyc.zip"
    & $farc a -q $cycZip $cycDir
    $ec18a = $LASTEXITCODE
    cmd /c rmdir "$cycJunc" | Out-Null
    if ($ec18a -ne 0) { throw "Cyclic junction pack failed with exit=$ec18a" }
    $cycList = (& $farc l --json $cycZip) | ConvertFrom-Json
    if (($cycList.entries | ForEach-Object { $_.name }) -match 'loop_back') {
        throw "Cyclic junction was traversed during pack!"
    }
    Write-Host "  [PASS] Cyclic NTFS junction skipped safely during pack (no infinite loop)" -ForegroundColor Green

    # 18b. NTFS directory junction escape blocked during extract (ZIP and TAR.ZST)
    $outZipEsc = "$work\esc_outside_zip"; $extZipEsc = "$work\esc_ext_zip"
    New-Item -ItemType Directory -Force -Path $outZipEsc, $extZipEsc | Out-Null
    $juncZip = "$extZipEsc\linkdir"
    cmd /c mklink /J "$juncZip" "$outZipEsc" | Out-Null
    $escZip = "$work\esc_junc.zip"
    $zf = [IO.Compression.ZipFile]::Open($escZip, [IO.Compression.ZipArchiveMode]::Create)
    $ze = $zf.CreateEntry("linkdir/pwned.txt")
    $sw = New-Object IO.StreamWriter($ze.Open()); $sw.Write("ESCAPED"); $sw.Close(); $zf.Dispose()
    $ErrorActionPreference = 'Continue'
    & $farc x $escZip -o $extZipEsc 2>&1 | Out-Null; $ec18bZip = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    cmd /c rmdir "$juncZip" | Out-Null
    if ($ec18bZip -ne 1 -or (Test-Path "$outZipEsc\pwned.txt")) {
        throw "ZIP NTFS junction escape was not blocked! exit=$ec18bZip"
    }

    $outTarEsc = "$work\esc_outside_tar"; $extTarEsc = "$work\esc_ext_tar"; $srcTarEsc = "$work\esc_src_tar"
    New-Item -ItemType Directory -Force -Path $outTarEsc, $extTarEsc, "$srcTarEsc\linkdir" | Out-Null
    [IO.File]::WriteAllText("$srcTarEsc\linkdir\pwned.txt", "ESCAPED_TAR")
    $escTz = "$work\esc_junc.tar.zst"
    Push-Location $srcTarEsc
    & $farc a -q $escTz .
    Pop-Location
    $juncTar = "$extTarEsc\linkdir"
    cmd /c mklink /J "$juncTar" "$outTarEsc" | Out-Null
    $ErrorActionPreference = 'Continue'
    & $farc x $escTz -o $extTarEsc 2>&1 | Out-Null; $ec18bTar = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    cmd /c rmdir "$juncTar" | Out-Null
    if ($ec18bTar -ne 1 -or (Test-Path "$outTarEsc\pwned.txt")) {
        throw "TAR.ZST NTFS junction escape was not blocked! exit=$ec18bTar"
    }
    Write-Host "  [PASS] NTFS directory junction escape blocked on both ZIP and TAR.ZST extract" -ForegroundColor Green

    # 18c. Complex & nested .gitignore (!negation, root slash-path, nested sub/.gitignore)
    $giRepo = "$work\gi_complex"
    New-Item -ItemType Directory -Force -Path "$giRepo\sub\local" | Out-Null
    [IO.File]::WriteAllText("$giRepo\.gitignore", "*.log`n!keep.log`nsub/secret.txt`n")
    [IO.File]::WriteAllText("$giRepo\sub\.gitignore", "local/drop.txt`n")
    [IO.File]::WriteAllText("$giRepo\drop.log", "drop")
    [IO.File]::WriteAllText("$giRepo\keep.log", "keep")
    [IO.File]::WriteAllText("$giRepo\sub\secret.txt", "secret")
    [IO.File]::WriteAllText("$giRepo\sub\ok.txt", "ok")
    [IO.File]::WriteAllText("$giRepo\sub\local\drop.txt", "nested_drop")
    [IO.File]::WriteAllText("$giRepo\sub\local\keep.txt", "nested_keep")
    $giZip = "$work\gi_complex.zip"
    & $farc a -q --gitignore $giZip $giRepo
    $giNames = ((& $farc l --json $giZip) | ConvertFrom-Json).entries | ForEach-Object { $_.name }
    $giJoined = $giNames -join ','
    if ($giJoined -match 'drop\.log|secret\.txt|local/drop\.txt') {
        throw "Complex/nested .gitignore leaked ignored files: $giJoined"
    }
    if (!($giJoined -match 'keep\.log') -or !($giJoined -match 'sub/ok\.txt') -or !($giJoined -match 'local/keep\.txt')) {
        throw "Complex/nested .gitignore over-filtered allowed files: $giJoined"
    }
    Write-Host "  [PASS] Complex & nested .gitignore (!negation, slash-paths, nested rules)" -ForegroundColor Green

    # 18d. Long Windows paths (>300 chars via \\?\)
    $longRoot = "$work\long_src"
    $seg = "d_" + ("x" * 55)
    $longRel = "$seg\$seg\$seg\$seg\$seg"
    $longFullDir = "$longRoot\$longRel"
    $longFullFile = "$longFullDir\deep_payload.txt"
    if ($longFullFile.Length -lt 300) { throw "Expected >300 char path, got $($longFullFile.Length)" }
    [IO.Directory]::CreateDirectory("\\?\$longFullDir") | Out-Null
    [IO.File]::WriteAllText("\\?\$longFullFile", "LONG_PATH_OK_2026")
    $longZip = "$work\long_path.zip"
    & $farc a -q $longZip $longRoot
    if ($LASTEXITCODE -ne 0) { throw "Long path pack failed" }
    $longExt = "$work\long_ext"
    & $farc x -q $longZip -o $longExt
    if ($LASTEXITCODE -ne 0) { throw "Long path extract failed" }
    $longGot = [IO.File]::ReadAllText("\\?\$longExt\long_src\$longRel\deep_payload.txt")
    cmd /c rd /s /q "\\?\$longRoot" | Out-Null
    cmd /c rd /s /q "\\?\$longExt" | Out-Null
    if ($longGot -ne "LONG_PATH_OK_2026") { throw "Long path payload mismatch: '$longGot'" }
    Write-Host "  [PASS] Long Windows paths ($($longFullFile.Length) chars, \\?\) packed & extracted cleanly" -ForegroundColor Green

    # 18e. Locked Windows file (FileShare.None) fails cleanly with exit 1
    $lockFile = "$work\locked.bin"
    [IO.File]::WriteAllText($lockFile, "LOCKED_CONTENT")
    $lockStream = [IO.File]::Open($lockFile, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    try {
        $ErrorActionPreference = 'Continue'
        & $farc a -q "$work\locked.zip" $lockFile 2>&1 | Out-Null; $ec18e = $LASTEXITCODE
        $ErrorActionPreference = $prevEap
    } finally {
        $lockStream.Dispose()
    }
    if ($ec18e -ne 1) { throw "Locked file expected clean exit 1, got $ec18e" }
    Write-Host "  [PASS] Locked Windows file (FileShare.None) rejected cleanly with exit 1" -ForegroundColor Green

    # 18f. NTFS case-collision parallel extraction (-t 8) on both ZIP and TAR.ZST
    $ccZip = "$work\case_collide.zip"
    $zf = [IO.Compression.ZipFile]::Open($ccZip, [IO.Compression.ZipArchiveMode]::Create)
    for ($ci = 0; $ci -lt 25; $ci++) {
        foreach ($pair in @(@("sub/item_$ci.txt", "LOWER_$ci"), @("sub/ITEM_$ci.TXT", "UPPER_$ci"))) {
            $ze = $zf.CreateEntry($pair[0])
            $sw = New-Object IO.StreamWriter($ze.Open()); $sw.Write($pair[1]); $sw.Close()
        }
    }
    $zf.Dispose()
    $ccZipOut = "$work\cc_zip_out"
    & $farc x -q -t 8 $ccZip -o $ccZipOut
    if ($LASTEXITCODE -ne 0) { throw "ZIP NTFS case-collision extract failed" }
    for ($ci = 0; $ci -lt 25; $ci++) {
        if ([IO.File]::ReadAllText("$ccZipOut\sub\item_$ci.txt") -ne "UPPER_$ci") {
            throw "ZIP case-collision last-writer-wins failed at item_$ci"
        }
    }

    $ccRawTar = "$work\case_collide.raw.tar"
    $msTar = New-Object IO.MemoryStream
    for ($ci = 0; $ci -lt 25; $ci++) {
        foreach ($pair in @(@("sub/item_$ci.txt", "LOWER_$ci"), @("sub/ITEM_$ci.TXT", "UPPER_$ci"))) {
            $hdr = New-Object byte[] 512
            $nb = [Text.Encoding]::ASCII.GetBytes($pair[0])
            $pb = [Text.Encoding]::ASCII.GetBytes($pair[1])
            [Array]::Copy($nb, 0, $hdr, 0, $nb.Length)
            [Array]::Copy([Text.Encoding]::ASCII.GetBytes("0000644`0"), 0, $hdr, 100, 8)
            [Array]::Copy([Text.Encoding]::ASCII.GetBytes([Convert]::ToString($pb.Length, 8).PadLeft(11, '0') + "`0"), 0, $hdr, 124, 12)
            $hdr[156] = [byte][char]'0'
            [Array]::Copy([Text.Encoding]::ASCII.GetBytes("ustar"), 0, $hdr, 257, 5)
            for ($k = 148; $k -lt 156; $k++) { $hdr[$k] = 32 }
            $sum = 0; for ($k = 0; $k -lt 512; $k++) { $sum += $hdr[$k] }
            [Array]::Copy([Text.Encoding]::ASCII.GetBytes(([Convert]::ToString($sum, 8).PadLeft(6, '0')) + "`0 "), 0, $hdr, 148, 8)
            $msTar.Write($hdr, 0, 512)
            $blk = New-Object byte[] 512
            [Array]::Copy($pb, 0, $blk, 0, $pb.Length)
            $msTar.Write($blk, 0, 512)
        }
    }
    $msTar.Write((New-Object byte[] 1024), 0, 1024)
    [IO.File]::WriteAllBytes($ccRawTar, $msTar.ToArray()); $msTar.Dispose()
    $ccTmpZst = "$work\case_collide.raw.zst"
    $ccTz = "$work\case_collide.tar.zst"
    & $farc a -q -t 4 $ccTmpZst $ccRawTar
    Move-Item -Force $ccTmpZst $ccTz
    Remove-Item -Force $ccRawTar
    $ccTzOut = "$work\cc_tz_out"
    & $farc x -q -t 8 $ccTz -o $ccTzOut
    if ($LASTEXITCODE -ne 0) { throw "TAR.ZST NTFS case-collision extract failed" }
    for ($ci = 0; $ci -lt 25; $ci++) {
        if ([IO.File]::ReadAllText("$ccTzOut\sub\item_$ci.txt") -ne "UPPER_$ci") {
            throw "TAR.ZST case-collision last-writer-wins failed at item_$ci"
        }
    }
    Write-Host "  [PASS] Parallel NTFS case-collision extract (-t 8, 25 pairs) on ZIP and TAR.ZST" -ForegroundColor Green

    # 18g. Multithreaded stress loop (4 cycles x -t 4 / -t 8 across ZIP + Seekable TAR.ZST + grep)
    $stSrc = "$work\mt_src"
    New-Item -ItemType Directory -Force -Path "$stSrc\sub" | Out-Null
    for ($si = 0; $si -lt 30; $si++) {
        [IO.File]::WriteAllText("$stSrc\sub\f_$si.txt", ("mt_line_${si}_NEEDLE_OK`n" * 40))
    }
    [IO.File]::WriteAllText("$stSrc\big5m.txt", ("BIG_MT_NEEDLE_OK_0123456789abcdef`n" * 150000))
    foreach ($th in @(4, 8, 4, 8)) {
        $stZ = "$work\mt_$th.zip"; $stTz = "$work\mt_$th.tar.zst"
        $stZo = "$work\mt_zo_$th"; $stTzo = "$work\mt_tzo_$th"
        if (Test-Path $stZo) { Remove-Item -Recurse -Force $stZo }
        if (Test-Path $stTzo) { Remove-Item -Recurse -Force $stTzo }
        & $farc a -q -l 1 -t $th $stZ $stSrc
        if ($LASTEXITCODE -ne 0) { throw "MT stress zip pack failed (-t $th)" }
        & $farc t -q -t $th $stZ
        if ($LASTEXITCODE -ne 0) { throw "MT stress zip test failed (-t $th)" }
        & $farc x -q -t $th $stZ -o $stZo
        if ($LASTEXITCODE -ne 0) { throw "MT stress zip extract failed (-t $th)" }
        $gz = (& $farc grep --json --max 15 -t $th $stZ "NEEDLE_OK") | ConvertFrom-Json
        if (!$gz.ok -or $gz.matches_found -ne 15) { throw "MT stress zip grep failed (-t $th)" }

        & $farc a -q --seekable -l 1 -t $th $stTz $stSrc
        if ($LASTEXITCODE -ne 0) { throw "MT stress tar.zst pack failed (-t $th)" }
        & $farc t -q -t $th $stTz
        if ($LASTEXITCODE -ne 0) { throw "MT stress tar.zst test failed (-t $th)" }
        & $farc x -q -t $th $stTz -o $stTzo
        if ($LASTEXITCODE -ne 0) { throw "MT stress tar.zst extract failed (-t $th)" }
        $gt = (& $farc grep --json --max 15 -t $th $stTz "NEEDLE_OK") | ConvertFrom-Json
        if (!$gt.ok -or $gt.matches_found -ne 15) { throw "MT stress tar.zst grep failed (-t $th)" }
    }
    Assert-TreeEqual $stSrc "$work\mt_zo_8\mt_src"  "MT stress (-t 8) ZIP roundtrip"
    Assert-TreeEqual $stSrc "$work\mt_tzo_8\mt_src" "MT stress (-t 8) Seekable TAR.ZST roundtrip"

    # 18h. Replay all binary fuzz crash reproducers in fuzz/crashes_regress/
    $fuzzRegDir = Join-Path $root 'fuzz\crashes_regress'
    if (Test-Path $fuzzRegDir) {
        $reproFiles = Get-ChildItem -File $fuzzRegDir | Where-Object { $_.Extension -in '.zip', '.zst', '.tar' }
        foreach ($rf in $reproFiles) {
            $targetArc = $rf.FullName
            $tmpWrapped = $null
            if ($rf.Extension -eq '.tar') {
                $tmpRawZst = "$work\repro_$($rf.BaseName).zst"
                $tmpWrapped = "$work\repro_$($rf.BaseName).tar.zst"
                & $farc a -q $tmpRawZst $rf.FullName
                if ($LASTEXITCODE -ne 0) { throw "Failed to wrap tar reproducer '$($rf.Name)'" }
                Move-Item -Force $tmpRawZst $tmpWrapped
                $targetArc = $tmpWrapped
            }
            foreach ($op in @('l', 't')) {
                $ErrorActionPreference = 'Continue'
                & $farc $op $targetArc 2>&1 | Out-Null; $ecR = $LASTEXITCODE
                $ErrorActionPreference = $prevEap
                if ($ecR -ne 0 -and $ecR -ne 1) {
                    throw "Fuzz reproducer '$($rf.Name)' ($op) crashed with exit=$ecR"
                }
            }
            if ($tmpWrapped -and (Test-Path $tmpWrapped)) { Remove-Item -Force $tmpWrapped }
        }
        Write-Host "  [PASS] Replayed $($reproFiles.Count) binary libFuzzer crash reproducers (l + t, 0 crashes)" -ForegroundColor Green
    }

    # 19. v1.1 Formats (.tar.gz / .tgz / .gz / .tar), PK Magic, --glob & Strict Agent Ergonomics
    # 19a. Parallel .tar.gz creation, bidirectional interop (farc <-> tar.exe & 7-Zip), cat & grep
    $tgzArc = "$work\farc_test.tar.gz"
    & $farc a -q -t 8 $tgzArc $src
    if ($LASTEXITCODE -ne 0) { throw "farc .tar.gz pack failed" }
    $tgzExtF = "$work\ext_tgz_farc"
    & $farc x -q -t 8 $tgzArc -o $tgzExtF
    Assert-TreeEqual $src "$tgzExtF\corpus" "farc .tar.gz -> farc extract"
    $tgzExtTar = "$work\ext_tgz_bsdtar"
    New-Item -ItemType Directory -Force -Path $tgzExtTar | Out-Null
    & $bsdtar -xzf $tgzArc -C $tgzExtTar
    if ($LASTEXITCODE -ne 0) { throw "Windows tar.exe failed on farc .tar.gz" }
    Assert-TreeEqual $src "$tgzExtTar\corpus" "farc .tar.gz -> Windows tar.exe extract"
    & $sevenz t $tgzArc | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "7-Zip failed integrity check on farc .tar.gz" }
    $bsdtarTgz = "$work\bsdtar_made.tgz"
    & $bsdtar -czf $bsdtarTgz -C $work corpus
    $tgzExtFromTar = "$work\ext_tgz_from_bsdtar"
    & $farc x -q $bsdtarTgz -o $tgzExtFromTar
    Assert-TreeEqual $src "$tgzExtFromTar\corpus" "Windows tar.exe .tgz -> farc extract"
    # Corrupt 1 byte inside .tar.gz -> rejected with informative JSON error
    $badTgz = "$work\corrupt.tar.gz"
    $tb = [IO.File]::ReadAllBytes($tgzArc)
    $tb[[int]($tb.Length / 2)] = $tb[[int]($tb.Length / 2)] -bxor 0x55
    [IO.File]::WriteAllBytes($badTgz, $tb)
    $ErrorActionPreference = 'Continue'
    $badTgzJson = (& $farc t --json $badTgz 2>$null | Out-String); $ecBadTgz = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    $btObj = $badTgzJson | ConvertFrom-Json
    if ($ecBadTgz -ne 1 -or $btObj.ok -or !($btObj.error -match 'gzip')) {
        throw "Corrupt .tar.gz JSON error check failed: exit=$ecBadTgz json=$badTgzJson"
    }
    Write-Host "  [PASS] .tar.gz/.tgz parallel pack, tar.exe/7-Zip interop & corruption detection" -ForegroundColor Green

    # 19b. Single-file parallel .gz (>2.5 MB multi-chunk), cat/grep --json & concatenated multi-member .gz
    $gzSrc = "$work\gz_big.log"
    $sbGz = New-Object Text.StringBuilder
    for ($gi = 1; $gi -le 55000; $gi++) {
        $tag = if ($gi -eq 42000) { 'CRITICAL_NEEDLE_42K' } else { 'info_ok' }
        [void]$sbGz.Append("2026-12-14 row=$gi tag=$tag payload=0123456789abcdef`n")
    }
    [IO.File]::WriteAllText($gzSrc, $sbGz.ToString(), [Text.UTF8Encoding]::new($false))
    $gzArc = "$work\gz_big.log.gz"
    & $farc a -q -t 8 $gzArc $gzSrc
    if ($LASTEXITCODE -ne 0) { throw "farc single-file .gz pack failed" }
    & $sevenz t $gzArc | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "7-Zip failed on farc parallel .gz" }
    $gzOutDir = "$work\gz_out"
    & $farc x -q $gzArc -o $gzOutDir
    if ((Get-FileHash $gzSrc -Algorithm SHA256).Hash -ne (Get-FileHash "$gzOutDir\gz_big.log" -Algorithm SHA256).Hash) {
        throw "Single-file .gz roundtrip SHA-256 mismatch"
    }
    $gzGrep = (& $farc grep --json $gzArc "CRITICAL_NEEDLE_42K") | ConvertFrom-Json
    if (!$gzGrep.ok -or $gzGrep.format -ne 'gz' -or $gzGrep.matches_found -ne 1 -or $gzGrep.matches[0].line -ne 42000) {
        throw "farc grep --json on .gz failed"
    }
    # Multi-member concatenated .gz
    $p1 = "$work\mm1.txt"; $p2 = "$work\mm2.txt"
    [IO.File]::WriteAllText($p1, "PART_ONE`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText($p2, "PART_TWO`n", [Text.UTF8Encoding]::new($false))
    & $farc a -q "$work\mm1.gz" $p1; & $farc a -q "$work\mm2.gz" $p2
    $mmCombined = "$work\mm_both.txt.gz"
    [IO.File]::WriteAllBytes($mmCombined, ([IO.File]::ReadAllBytes("$work\mm1.gz") + [IO.File]::ReadAllBytes("$work\mm2.gz")))
    $mmCat = (& $farc cat --json $mmCombined) | ConvertFrom-Json
    if (!$mmCat.ok -or $mmCat.content -ne "PART_ONE`nPART_TWO`n") {
        throw "Multi-member concatenated .gz cat failed: $($mmCat.content)"
    }
    Write-Host "  [PASS] Single-file parallel .gz (>2.5 MB), grep line #42000 & multi-member .gz" -ForegroundColor Green

    # 19c. Uncompressed streaming .tar + ustar magic auto-detect
    $rawTarArc = "$work\farc_raw.tar"
    & $farc a -q $rawTarArc $src
    if ($LASTEXITCODE -ne 0) { throw "farc .tar pack failed" }
    $rawTarExt = "$work\ext_raw_tar"
    & $farc x -q $rawTarArc -o $rawTarExt
    Assert-TreeEqual $src "$rawTarExt\corpus" "farc .tar -> farc extract"
    $renamedTar = "$work\renamed_tar_magic.bin"
    Copy-Item $rawTarArc $renamedTar
    $tarMagicList = (& $farc l --json --max 5 $renamedTar) | ConvertFrom-Json
    if (!$tarMagicList.ok -or $tarMagicList.format -ne 'tar' -or $tarMagicList.total_entries -lt 300) {
        throw "Raw .tar ustar magic auto-detection failed"
    }
    Write-Host "  [PASS] Uncompressed .tar roundtrip & ustar magic detection" -ForegroundColor Green

    # 19d. PK magic auto-detect (.docx / .whl) + --glob across l, grep, and selective x (ZIP & TAR.GZ)
    $globSrc = "$work\glob_src"
    New-Item -ItemType Directory -Force -Path "$globSrc\code", "$globSrc\docs", "$globSrc\assets" | Out-Null
    [IO.File]::WriteAllText("$globSrc\code\app.py", "def run(): return 'GLOB_TOKEN_OK'`n")
    [IO.File]::WriteAllText("$globSrc\docs\guide.md", "# Docs GLOB_TOKEN_OK`n")
    [IO.File]::WriteAllBytes("$globSrc\assets\blob.bin", [byte[]]@(0, 1, 2, 3, 4))
    $pkDocx = "$work\fake_office.docx"
    & $farc a -q "$work\glob_src.zip" $globSrc
    Copy-Item "$work\glob_src.zip" $pkDocx
    $globTgz = "$work\glob_src.tar.gz"
    & $farc a -q $globTgz $globSrc

    foreach ($gArc in @($pkDocx, $globTgz)) {
        $gl = (& $farc l --json --glob "*.py" $gArc) | ConvertFrom-Json
        if (!$gl.ok -or $gl.total_entries -ne 1 -or !($gl.entries[0].name -match 'app\.py$')) {
            throw "--glob l failed on $gArc"
        }
        $gg = (& $farc grep --json --glob "*.md" $gArc "GLOB_TOKEN_OK") | ConvertFrom-Json
        if (!$gg.ok -or $gg.matches_found -ne 1 -or !($gg.matches[0].file -match 'guide\.md$')) {
            throw "--glob grep failed on $gArc"
        }
        $selDir = "$work\sel_$([IO.Path]::GetFileNameWithoutExtension($gArc))"
        if (Test-Path $selDir) { Remove-Item -Recurse -Force $selDir }
        & $farc x -q --glob "*.py" $gArc -o $selDir
        $selFiles = @(Get-ChildItem -Recurse -File $selDir | Select-Object -ExpandProperty Name)
        if ($selFiles.Count -ne 1 -or $selFiles[0] -ne 'app.py') {
            throw "--glob selective extract failed on $gArc : $($selFiles -join ',')"
        }
    }
    Write-Host "  [PASS] PK-magic (.docx) + '--glob' filtering on l, grep, and selective x (ZIP & TAR.GZ)" -ForegroundColor Green

    # 19e. Strict CLI guard: farc x <archive> <extra_pos> without -o fails cleanly with JSON diagnostic
    $cwdGuard = "$work\cwd_guard"
    New-Item -ItemType Directory -Force -Path $cwdGuard | Out-Null
    Push-Location $cwdGuard
    $ErrorActionPreference = 'Continue'
    $strictJson = (& $farc x --json "$work\glob_src.zip" accidental_outdir 2>$null | Out-String); $ecStrict = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    Pop-Location
    $sj = $strictJson | ConvertFrom-Json
    $spilled = @(Get-ChildItem -Force $cwdGuard)
    if ($ecStrict -ne 1 -or $sj.ok -or !($sj.error -match '-o') -or $spilled.Count -ne 0) {
        throw "Strict 'farc x' positional check failed: exit=$ecStrict spilled=$($spilled.Count) json=$strictJson"
    }
    Write-Host "  [PASS] Strict 'farc x' rejects stray positional outdir without spilling files (JSON diagnostic)" -ForegroundColor Green

    # 20. v1.2 Streaming Gzip (unlimited), grep -C, --sha256, Parallel Seekable Zst Grep & farc batch
    # 20a. grep -C 1 --json (before/after context lines) on ZIP & TAR.GZ
    $ctxSrc = "$work\ctx_src"
    New-Item -ItemType Directory -Force -Path "$ctxSrc\src", "$ctxSrc\img" | Out-Null
    [IO.File]::WriteAllText("$ctxSrc\src\a.c", "l1_before`nl2_CTX_MATCH_OK`nl3_after`nl4_tail`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllBytes("$ctxSrc\img\pic.png", [Text.Encoding]::ASCII.GetBytes("PNG_SHA_TEST_DATA_2026"))
    $ctxZip = "$work\ctx.zip"; $ctxTgz = "$work\ctx.tar.gz"
    & $farc a -q $ctxZip $ctxSrc; & $farc a -q $ctxTgz $ctxSrc
    foreach ($ca in @($ctxZip, $ctxTgz)) {
        $gc = (& $farc grep --json -C 1 --glob "*.c" $ca "CTX_MATCH_OK") | ConvertFrom-Json
        if (!$gc.ok -or $gc.matches_found -ne 1 -or $gc.matches[0].line -ne 2 -or
            $gc.matches[0].before[0] -ne 'l1_before' -or $gc.matches[0].after[0] -ne 'l3_after') {
            throw "grep -C 1 failed on $ca"
        }
    }
    Write-Host "  [PASS] 'farc grep -C 1 --json' context lines (before/after) on ZIP & TAR.GZ" -ForegroundColor Green

    # 20b. Built-in --sha256 on selective extraction (ZIP & TAR.GZ)
    $expSha = (Get-FileHash "$ctxSrc\img\pic.png" -Algorithm SHA256).Hash.ToLower()
    foreach ($ca in @($ctxZip, $ctxTgz)) {
        $shaOut = "$work\sha_out_$([IO.Path]::GetExtension($ca).Trim('.'))"
        $xr = (& $farc x --json --sha256 --glob "*.png" $ca -o $shaOut) | ConvertFrom-Json
        if (!$xr.ok -or $xr.files.Count -ne 1 -or $xr.files[0].sha256 -ne $expSha) {
            throw "x --sha256 failed on $ca : got $($xr.files[0].sha256), exp $expSha"
        }
    }
    Write-Host "  [PASS] Built-in 'farc x --sha256 --json --glob' verified against SHA-256" -ForegroundColor Green

    # 20c. Unlimited streaming RFC 1951/1952 Gzip (>20 MB bypasses 16 MB AVX2 fast path) + corrupt CRC32 check
    $s22Raw = "$work\stream22m.log"
    $fs22 = [IO.File]::Create($s22Raw)
    $blk22 = [Text.Encoding]::ASCII.GetBytes(("2026-12-14 level=INFO msg=stream_gz_padding_line_0123456789abcd`n") * 16384) # 1 MiB
    for ($m = 0; $m -lt 21; $m++) { $fs22.Write($blk22, 0, $blk22.Length) }
    $needle22 = [Text.Encoding]::ASCII.GetBytes("2026-12-14 level=FATAL msg=STREAM_GZ_22MB_MARKER_OK_777`n")
    $fs22.Write($needle22, 0, $needle22.Length)
    $fs22.Write($blk22, 0, $blk22.Length)
    $fs22.Close()
    $s22Gz = "$work\stream22m.log.gz"
    & $farc a -q -l 1 $s22Gz $s22Raw
    $g22 = (& $farc grep --json $s22Gz "STREAM_GZ_22MB_MARKER_OK_777") | ConvertFrom-Json
    if (!$g22.ok -or $g22.matches_found -ne 1 -or $g22.matches[0].line -ne (21 * 16384 + 1)) {
        throw "Streaming 22 MB .gz grep failed"
    }
    $s22Bad = "$work\stream22m_bad.log.gz"
    $b22 = [IO.File]::ReadAllBytes($s22Gz); $b22[$b22.Length - 6] = $b22[$b22.Length - 6] -bxor 1
    [IO.File]::WriteAllBytes($s22Bad, $b22)
    $ErrorActionPreference = 'Continue'
    $bad22Out = (& $farc t --json $s22Bad 2>$null | Out-String); $ecBad22 = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($ecBad22 -ne 1 -or !(($bad22Out | ConvertFrom-Json).error -match 'CRC32')) {
        throw "Streaming .gz corrupt CRC32 check failed"
    }
    Write-Host "  [PASS] Unlimited streaming Gzip (>20 MB) grep + CRC32 verification" -ForegroundColor Green

    # 20d. Parallel worker-side Seekable .zst grep (match spanning 2 MB frame boundary!)
    $sbRaw = "$work\seek_bound.log"
    $fsB = [IO.File]::Create($sbRaw)
    $line64 = [Text.Encoding]::ASCII.GetBytes(("B" * 63) + "`n")
    for ($bi = 0; $bi -lt 32767; $bi++) { $fsB.Write($line64, 0, 64) }
    $span = [Text.Encoding]::ASCII.GetBytes(("X" * 54) + "FRAME_BOUNDARY_SPAN_OK`n")
    $fsB.Write($span, 0, $span.Length)
    for ($m = 0; $m -lt 6; $m++) { $fsB.Write($blk22, 0, $blk22.Length) }
    $fsB.Close()
    $sbZst = "$work\seek_bound.log.zst"
    & $farc a -q --seekable -l 1 $sbZst $sbRaw
    $gb = (& $farc grep --json $sbZst "FRAME_BOUNDARY_SPAN_OK") | ConvertFrom-Json
    if (!$gb.ok -or !$gb.seekable -or $gb.matches_found -ne 1 -or $gb.matches[0].line -ne 32768) {
        throw "Parallel Seekable .zst boundary-spanning grep failed"
    }
    Write-Host "  [PASS] Multi-core parallel Seekable .zst grep (exact 2 MB frame-boundary match #32768)" -ForegroundColor Green

    # 20e. 'farc batch' NDJSON single-process dispatcher (mixed ok + errors + zero stderr under EAP=Stop)
    $bOut = "$work\batch_out"
    $bLines = @(
        (@("l", "--json", $ctxZip) | ConvertTo-Json -Compress),
        (@("grep", "--json", "-C", "1", "--glob", "*.c", $ctxZip, "CTX_MATCH_OK") | ConvertTo-Json -Compress),
        (@("x", "--json", "--sha256", "--glob", "*.png", $ctxTgz, "-o", $bOut) | ConvertTo-Json -Compress),
        (@("t", "--json", "$work\does_not_exist.zip") | ConvertTo-Json -Compress),
        (@("t", "--json", $s22Bad) | ConvertTo-Json -Compress),
        (@("grep", "--json", $sbZst, "FRAME_BOUNDARY_SPAN_OK") | ConvertTo-Json -Compress)
    ) -join "`n"
    $bErrFile = "$work\batch_stderr.txt"
    $ErrorActionPreference = 'Stop'
    $bRes = ($bLines | & $farc batch 2>$bErrFile) | ForEach-Object { $_ | ConvertFrom-Json }
    $ErrorActionPreference = $prevEap
    $bErrLen = if (Test-Path $bErrFile) { (Get-Item $bErrFile).Length } else { 0 }
    if ($bErrLen -ne 0) {
        throw "farc batch wrote $bErrLen bytes to stderr in JSON mode: $(Get-Content $bErrFile -Raw)"
    }
    if ($bRes.Count -ne 6 -or !$bRes[0].ok -or !$bRes[1].ok -or $bRes[1].matches[0].before[0] -ne 'l1_before' -or
        !$bRes[2].ok -or $bRes[2].files[0].sha256 -ne $expSha -or $bRes[3].ok -or !($bRes[3].error -match 'cannot open') -or
        $bRes[4].ok -or !($bRes[4].error -match 'CRC32') -or !$bRes[5].ok -or $bRes[5].matches[0].line -ne 32768) {
        throw "farc batch NDJSON verification failed"
    }
    Write-Host "  [PASS] 'farc batch' NDJSON single-process mode (6 mixed cmds, 0-byte stderr under EAP=Stop)" -ForegroundColor Green

    Remove-Item -Recurse -Force $work
    Write-Host "ALL 54 CORRECTNESS, SECURITY, HARDENING, FORMAT, BATCH & INTEROP TESTS PASSED!" -ForegroundColor Green
}

# ==============================================================================
# PART 2: HEAD-TO-HEAD BENCHMARK VS 7-ZIP, WINRAR, WINDOWS TAR
# ==============================================================================
if (!$SkipBench) {
    Write-Host "`n============================================================" -ForegroundColor Cyan
    Write-Host " PART 2: HEAD-TO-HEAD BENCHMARK (farc vs 7-Zip vs WinRAR vs tar)" -ForegroundColor Cyan
    Write-Host "============================================================" -ForegroundColor Cyan

    # Binary size comparison
    Write-Host "`n--- 1. Binary Size Comparison ---" -ForegroundColor Yellow
    $farcSz   = (Get-Item $farc).Length
    $sz7Cli   = (Get-Item $sevenz).Length + (Get-Item 'C:\Program Files\7-Zip\7z.dll').Length
    $sz7Gui   = $sz7Cli + (Get-Item 'C:\Program Files\7-Zip\7zFM.exe').Length
    $szRar    = (Get-Item $rar).Length
    $szWinrar = (Get-Item $winrar).Length
    @(
        [PSCustomObject]@{ Tool = 'farc.exe (ZIP+Zstd, 0 DLLs)'; Bytes = $farcSz;   KB = [math]::Round($farcSz/1024,1);   RatioVsFarc = '1.00x' }
        [PSCustomObject]@{ Tool = 'Rar.exe (WinRAR CLI)';        Bytes = $szRar;    KB = [math]::Round($szRar/1024,1);    RatioVsFarc = ("{0:F2}x" -f ($szRar/$farcSz)) }
        [PSCustomObject]@{ Tool = '7z.exe + 7z.dll (CLI)';       Bytes = $sz7Cli;   KB = [math]::Round($sz7Cli/1024,1);   RatioVsFarc = ("{0:F2}x" -f ($sz7Cli/$farcSz)) }
        [PSCustomObject]@{ Tool = 'WinRAR.exe (GUI)';            Bytes = $szWinrar; KB = [math]::Round($szWinrar/1024,1); RatioVsFarc = ("{0:F2}x" -f ($szWinrar/$farcSz)) }
        [PSCustomObject]@{ Tool = '7-Zip CLI+GUI (7zFM+dll)';    Bytes = $sz7Gui;   KB = [math]::Round($sz7Gui/1024,1);   RatioVsFarc = ("{0:F2}x" -f ($sz7Gui/$farcSz)) }
    ) | Format-Table -AutoSize

    # Prepare 3 realistic benchmark datasets
    $broot = Join-Path $root 'bench_work'
    if (Test-Path $broot) { Remove-Item -Recurse -Force $broot }
    New-Item -ItemType Directory -Force -Path $broot | Out-Null

    # Dataset A: Real C/H/MD source code tree (~1,500 files, ~40 MB)
    Write-Host "Generating benchmark datasets..."
    $dsA = Join-Path $broot 'ds_src_tree'
    New-Item -ItemType Directory -Force -Path $dsA | Out-Null
    $realFiles = Get-ChildItem -Recurse -File "$root\third_party\zstd\lib", "$root\third_party\libdeflate\lib" | Where-Object { $_.Extension -in '.c','.h','.S' }
    for ($rep = 1; $rep -le 10; $rep++) {
        $modDir = Join-Path $dsA "module_$rep"
        New-Item -ItemType Directory -Force -Path $modDir | Out-Null
        foreach ($rf in $realFiles) {
            Copy-Item $rf.FullName (Join-Path $modDir $rf.Name)
        }
    }
    $dsASize = (Get-ChildItem -Recurse -File $dsA | Measure-Object Length -Sum).Sum
    $dsACnt  = (Get-ChildItem -Recurse -File $dsA).Count

    # Dataset B: Single large 100 MB JSON/Log file
    $dsB = Join-Path $broot 'ds_big_100mb.jsonl'
    $fs = [IO.File]::Create($dsB)
    $block = [Text.StringBuilder]::new(1024 * 1024)
    $i = 0
    while ($block.Length -lt 1024 * 1024) {
        [void]$block.AppendFormat('{{"ts":"2026-12-08T10:{0:D2}:{1:D2}.{2:D3}Z","svc":"api-gw","uid":{3},"lat_ms":{4},"path":"/v2/items/{5}","status":200,"ok":true}}', ($i % 60), (($i * 7) % 60), ($i % 1000), (10000 + ($i % 5000)), (1 + ($i % 120)), ($i % 997))
        [void]$block.Append("`n")
        $i++
    }
    $blockBytes = [Text.Encoding]::UTF8.GetBytes($block.ToString())
    for ($m = 0; $m -lt 100; $m++) { $fs.Write($blockBytes, 0, $blockBytes.Length) }
    $fs.Close()
    $dsBSize = (Get-Item $dsB).Length

    # Dataset B2: Realistic NON-repeating 100 MB log/code stream
    $dsB2 = Join-Path $broot 'ds_real_100mb.log'
    $fs2 = [IO.File]::Create($dsB2)
    $srcBytes = [IO.File]::ReadAllBytes("$root\third_party\zstd\lib\compress\zstd_compress.c")
    $rngR = [System.Random]::new(42)
    $rbuf = New-Object byte[] (1024 * 1024)
    for ($m = 0; $m -lt 100; $m++) {
        $off = 0
        while ($off -lt $rbuf.Length) {
            $s0 = $rngR.Next(0, [Math]::Max(1, $srcBytes.Length - 4096))
            $sl = [Math]::Min(4096, $rbuf.Length - $off)
            [Array]::Copy($srcBytes, $s0, $rbuf, $off, $sl)
            $rbuf[$off] = [byte](($m * 31 + $off) -band 0xFF)
            $off += $sl
        }
        $fs2.Write($rbuf, 0, $rbuf.Length)
    }
    $fs2.Close()
    $dsB2Size = (Get-Item $dsB2).Length

    # Dataset C: Mixed backup (30 MB source + 30 MB incompressible random binary)
    $dsC = Join-Path $broot 'ds_mixed'
    New-Item -ItemType Directory -Force -Path "$dsC\code", "$dsC\media" | Out-Null
    for ($rep = 1; $rep -le 6; $rep++) {
        $modDir = Join-Path "$dsC\code" "pkg_$rep"
        New-Item -ItemType Directory -Force -Path $modDir | Out-Null
        foreach ($rf in $realFiles) { Copy-Item $rf.FullName (Join-Path $modDir $rf.Name) }
    }
    $rng2 = [System.Random]::new(99999)
    for ($k = 1; $k -le 15; $k++) {
        $buf = New-Object byte[] (2 * 1024 * 1024)
        $rng2.NextBytes($buf)
        [IO.File]::WriteAllBytes("$dsC\media\video_chunk_$k.bin", $buf)
    }
    $dsCSize = (Get-ChildItem -Recurse -File $dsC | Measure-Object Length -Sum).Sum
    $dsCCnt  = (Get-ChildItem -Recurse -File $dsC).Count

    Write-Host ("  Dataset A  (Source Tree):      {0:F2} MB ({1} files)" -f ($dsASize/1MB), $dsACnt)
    Write-Host ("  Dataset B1 (100MB Rep Log):    {0:F2} MB (1 file)" -f ($dsBSize/1MB))
    Write-Host ("  Dataset B2 (100MB Real Stream):{0:F2} MB (1 file)" -f ($dsB2Size/1MB))
    Write-Host ("  Dataset C  (Mixed Backup):     {0:F2} MB ({1} files)" -f ($dsCSize/1MB), $dsCCnt)

    function Run-BenchSet([string]$Name, [string]$InputPath, [long]$RawBytes) {
        Write-Host ("`n--- Dataset: {0} ({1:F2} MB) ---" -f $Name, ($RawBytes/1MB)) -ForegroundColor Yellow
        $arcDir = Join-Path $broot "arcs_$Name"
        $extDir = Join-Path $broot "ext_$Name"
        New-Item -ItemType Directory -Force -Path $arcDir | Out-Null

        # Warm OS page cache so first tool does not pay cold-disk penalty
        $warmArc = "$arcDir\_warm.zip"
        & $farc a -q -l 1 $warmArc $InputPath
        if (Test-Path $warmArc) { Remove-Item $warmArc -Force }

        $inParent = Split-Path -Parent $InputPath
        $inLeaf   = Split-Path -Leaf $InputPath

        $cases = @(
            @{
                Label = 'farc .zip (Deflate -l 6)'
                Arc   = "$arcDir\farc_l6.zip"
                Pack  = { param($a,$i) & $farc a -q -l 6 $a $i }
                Unpk  = { param($a,$o) & $farc x -q $a -o $o }
            },
            @{
                Label = 'farc .zip (Deflate -l 1)'
                Arc   = "$arcDir\farc_l1.zip"
                Pack  = { param($a,$i) & $farc a -q -l 1 $a $i }
                Unpk  = { param($a,$o) & $farc x -q $a -o $o }
            },
            @{
                Label = '7-Zip .zip (default -mx=5)'
                Arc   = "$arcDir\7z_def.zip"
                Pack  = { param($a,$i) & $sevenz a -tzip -mx=5 -mmt=on $a $i | Out-Null }
                Unpk  = { param($a,$o) & $sevenz x -y -o"$o" $a | Out-Null }
            },
            @{
                Label = '7-Zip .zip (fast -mx=1)'
                Arc   = "$arcDir\7z_mx1.zip"
                Pack  = { param($a,$i) & $sevenz a -tzip -mx=1 -mmt=on $a $i | Out-Null }
                Unpk  = { param($a,$o) & $sevenz x -y -o"$o" $a | Out-Null }
            },
            @{
                Label = 'WinRAR .zip (-afzip def)'
                Arc   = "$arcDir\winrar_def.zip"
                Pack  = { param($a,$i) [void](Invoke-WinRAR @('a', '-afzip', '-ep1', '-r', '-ibck', '-inul', $a, $i)) }
                Unpk  = { param($a,$o) New-Item -ItemType Directory -Force -Path $o | Out-Null; [void](Invoke-WinRAR @('x', '-y', '-ibck', '-inul', $a, "$o\")) }
            },
            @{
                Label = 'Win tar.exe .zip'
                Arc   = "$arcDir\bsdtar.zip"
                Pack  = { param($a,$i) & $bsdtar -a -cf $a -C $inParent $inLeaf }
                Unpk  = { param($a,$o) New-Item -ItemType Directory -Force -Path $o | Out-Null; & $bsdtar -xf $a -C $o }
            },
            @{
                Label = 'farc .tar.zst (Zstd -l 3)'
                Arc   = "$arcDir\farc_l3.tar.zst"
                Pack  = { param($a,$i) & $farc a -q -l 3 $a $i }
                Unpk  = { param($a,$o) & $farc x -q $a -o $o }
            },
            @{
                Label = 'farc .tar.zst (--seekable)'
                Arc   = "$arcDir\farc_seek.tar.zst"
                Pack  = { param($a,$i) & $farc a -q -l 3 --seekable $a $i }
                Unpk  = { param($a,$o) & $farc x -q $a -o $o }
            },
            @{
                Label = 'farc .zip (Zstd m93 -l 3)'
                Arc   = "$arcDir\farc_zstd.zip"
                Pack  = { param($a,$i) & $farc a -q -m zstd -l 3 $a $i }
                Unpk  = { param($a,$o) & $farc x -q $a -o $o }
            },
            @{
                Label = 'Win tar.exe .tar.zst'
                Arc   = "$arcDir\bsdtar.tar.zst"
                Pack  = { param($a,$i) & $bsdtar --zstd -cf $a -C $inParent $inLeaf }
                Unpk  = { param($a,$o) New-Item -ItemType Directory -Force -Path $o | Out-Null; & $bsdtar -xf $a -C $o }
            },
            @{
                Label = 'WinRAR .rar (RAR5 def)'
                Arc   = "$arcDir\winrar.rar"
                Pack  = { param($a,$i) & $rar a -ma5 -ep1 -r -idq $a $i | Out-Null }
                Unpk  = { param($a,$o) New-Item -ItemType Directory -Force -Path $o | Out-Null; & $rar x -y -idq $a "$o\" | Out-Null }
            },
            @{
                Label = '7-Zip .7z (LZMA2 def)'
                Arc   = "$arcDir\7z_def.7z"
                Pack  = { param($a,$i) & $sevenz a -t7z -mx=5 -mmt=on $a $i | Out-Null }
                Unpk  = { param($a,$o) & $sevenz x -y -o"$o" $a | Out-Null }
            }
        )

        $results = @()
        foreach ($c in $cases) {
            # Median of $Runs runs for statistically clean timings
            $packTimes = @()
            $unpkTimes = @()
            $arcSz = 0
            for ($run = 1; $run -le $Runs; $run++) {
                if (Test-Path $c.Arc) { Remove-Item $c.Arc -Force }
                $packTimes += (Measure-Cmd { & $c.Pack $c.Arc $InputPath })
                $arcSz = (Get-Item $c.Arc).Length

                if (Test-Path $extDir) { Remove-Item -Recurse -Force $extDir }
                $unpkTimes += (Measure-Cmd { & $c.Unpk $c.Arc $extDir })
                if (Test-Path $extDir) { Remove-Item -Recurse -Force $extDir }
            }
            $sp = $packTimes | Sort-Object
            $su = $unpkTimes | Sort-Object
            $medPack = $sp[[int]([math]::Floor($sp.Count / 2))]
            $medUnpk = $su[[int]([math]::Floor($su.Count / 2))]

            $results += [PSCustomObject]@{
                Tool         = $c.Label
                'Pack (s)'   = [math]::Round($medPack, 3)
                'Pack MB/s'  = [math]::Round(($RawBytes/1MB) / $medPack, 1)
                'Unpk (s)'   = [math]::Round($medUnpk, 3)
                'Unpk MB/s'  = [math]::Round(($RawBytes/1MB) / $medUnpk, 1)
                'Arc (MB)'   = [math]::Round($arcSz/1MB, 2)
                'Ratio'      = ("{0:F1}%" -f (100.0 * $arcSz / $RawBytes))
            }
        }
        $results | Format-Table -AutoSize
    }

    Run-BenchSet 'SourceTree'    $dsA  $dsASize
    Run-BenchSet 'Big100MB_Rep'  $dsB  $dsBSize
    Run-BenchSet 'Big100MB_Real' $dsB2 $dsB2Size
    Run-BenchSet 'Mixed60MB'     $dsC  $dsCSize

    # PART 3: AI-AGENT ZERO-UNPACK & SEEKABLE PARALLEL BENCHMARKS
    Write-Host "`n--- 3. AI-Agent Zero-Unpack (grep / cat) & Parallel Seekable Verify ---" -ForegroundColor Yellow
    $aiDir = Join-Path $broot 'ai_bench'
    New-Item -ItemType Directory -Force -Path $aiDir | Out-Null

    $srcZip  = "$aiDir\src.zip"
    $srcSeek = "$aiDir\src_seek.tar.zst"
    $bigZip  = "$aiDir\real100.zip"
    $bigZst  = "$aiDir\real100_seek.zst"
    & $farc a -q $srcZip $dsA
    & $farc a -q --seekable $srcSeek $dsA
    & $farc a -q $bigZip $dsB2
    & $farc a -q --seekable $bigZst $dsB2

    $tGrepZip = Measure-Cmd { & $farc grep --json --max 20 $srcZip "ZSTD_compressStream2" | Out-Null }
    $tGrepTz  = Measure-Cmd { & $farc grep --json --max 20 $srcSeek "ZSTD_compressStream2" | Out-Null }
    $tUnpk7zSearch = Measure-Cmd {
        $tmpU = "$aiDir\u7z"
        if (Test-Path $tmpU) { Remove-Item -Recurse -Force $tmpU }
        & $sevenz x -y -o"$tmpU" $srcZip | Out-Null
        Select-String -Path "$tmpU\**\*" -SimpleMatch "ZSTD_compressStream2" -ErrorAction SilentlyContinue | Select-Object -First 20 | Out-Null
        Remove-Item -Recurse -Force $tmpU
    }
    $tCatZip   = Measure-Cmd { & $farc cat --lines 1:50 --json $srcZip "ds_src_tree/module_5/zstd_compress.c" | Out-Null }
    $tTestSeek = Measure-Cmd { & $farc t -q $bigZst }
    $tGrepBig  = Measure-Cmd { & $farc grep --json --max 10 $bigZst "ZSTD_compressStream2" | Out-Null }

    @(
        [PSCustomObject]@{ Task = 'farc grep --json (36MB ZIP, 1250 files, 0 disk)';        'Time (s)' = [math]::Round($tGrepZip, 3);      'Throughput' = ("{0:F0} MB/s" -f (($dsASize/1MB)/$tGrepZip)) }
        [PSCustomObject]@{ Task = 'farc grep --json (36MB Seekable TAR.ZST, 0 disk)';       'Time (s)' = [math]::Round($tGrepTz, 3);       'Throughput' = ("{0:F0} MB/s" -f (($dsASize/1MB)/$tGrepTz)) }
        [PSCustomObject]@{ Task = 'Traditional: 7z unpack + Select-String (36MB disk I/O)'; 'Time (s)' = [math]::Round($tUnpk7zSearch, 3); 'Throughput' = ("{0:F0} MB/s" -f (($dsASize/1MB)/$tUnpk7zSearch)) }
        [PSCustomObject]@{ Task = 'farc cat --lines 1:50 --json (1 file from 36MB ZIP)';    'Time (s)' = [math]::Round($tCatZip, 3);       'Throughput' = 'O(1) instant' }
        [PSCustomObject]@{ Task = 'farc t (100MB Seekable .ZST, 4-core parallel verify)';   'Time (s)' = [math]::Round($tTestSeek, 3);     'Throughput' = ("{0:F0} MB/s" -f (($dsB2Size/1MB)/$tTestSeek)) }
        [PSCustomObject]@{ Task = 'farc grep --json (100MB Seekable .ZST, 0 disk)';         'Time (s)' = [math]::Round($tGrepBig, 3);      'Throughput' = ("{0:F0} MB/s" -f (($dsB2Size/1MB)/$tGrepBig)) }
    ) | Format-Table -AutoSize

    Remove-Item -Recurse -Force $broot
}
