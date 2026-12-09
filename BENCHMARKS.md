# farc v1.0.0 Benchmark Results & Optimization Notes

Test machine: **Intel Core i5-7300HQ** (4 physical cores, AVX2 / BMI2 / PCLMULQDQ), Windows, warm OS page cache, default Windows Defender active, best-of-2 v1.0 run.
Reproducibility: `powershell -ExecutionPolicy Bypass -File .\test_and_bench.ps1` (26 / 26 automated SHA-256, interop, and security tests pass; supports `-Runs N` median mode).

---

## 1. Binary Size & Dependencies

| Tool | Bytes | KB / MB | Ratio vs `farc` | Third-Party DLLs | Scope |
| --- | ---: | ---: | ---: | --- | --- |
| **`farc.exe` v1.0.0** | **759,808** | **742.0 KB** | **1.00x** | **0** *(Win32 only)* | Full ZIP (`0..12`), Full Zstd (`1..19` + LDM + Seekable), `cat`/`grep`/`--json`/`--code` |
| `Rar.exe` (WinRAR 7.23 CLI) | 835,792 | 816.2 KB | 1.10x | 0 | `.rar` (RAR5/RAR4), encryption, recovery records |
| `7z.exe + 7z.dll` (CLI) | 2,472,448 | 2.36 MB | 3.25x | `7z.dll` (1.81 MB) | 30+ formats (7z/LZMA2, ZIP, TAR, ISO, CAB, WIM, RAR unpack) |
| `WinRAR.exe` (GUI) | 3,354,320 | 3.20 MB | 4.41x | Bundled modules | GUI + RAR5/ZIP + wide unpack support |
| `7-Zip` CLI+GUI (`7zFM+dll+7z`) | 3,473,920 | 3.31 MB | 4.57x | `7z.dll` | GUI + 30+ formats |
| `Windows tar.exe` (`bsdtar`) | 77,824* | 76.0 KB* | - | OS `archiveint.dll` | Built-in `libarchive` (single-threaded) |

---

## 2. Speedup Summary Matrix

### 2.1. Standard `.zip` (Deflate): `farc .zip -l 6` vs competitors

| Dataset | vs `7-Zip .zip (-mx=5)` | vs `WinRAR .zip` | vs `Win tar.exe .zip` |
| --- | --- | --- | --- |
| **SourceTree** (36.28 MB, 1,250 files) | **8.1x** pack / **4.1x** unpack | **8.6x** pack / **7.2x** unpack | **7.6x** pack / **2.8x** unpack |
| **Big100MB_Rep** (100 MB, 1 file) | **35.1x** pack* / **2.0x** unpack / **-17% size** | **7.1x** pack / **6.0x** unpack / **-5% size** | **8.7x** pack / **1.2x** unpack / **-10% size** |
| **Big100MB_Real** (100 MB, 1 file) | **39.7x** pack* / **2.5x** unpack | **5.1x** pack / **4.2x** unpack | **12.7x** pack / **1.8x** unpack |
| **Mixed60MB** (51.77 MB, code + binaries) | **3.4x** pack / **4.2x** unpack | **5.2x** pack / **10.7x** unpack | **5.3x** pack / **3.4x** unpack |

*\*Note: 7-Zip does not parallelize Deflate within a single file, so single-file `.zip` comparisons reflect 4-core `libdeflate` chunks against 1-core 7-Zip Deflate.*

### 2.2. Modern formats: `farc .tar.zst (-l 3)` vs `Win tar.exe`, `WinRAR .rar`, `7-Zip .7z`

| Dataset | vs `Win tar.exe .tar.zst` | vs `WinRAR .rar` (RAR5) | vs `7-Zip .7z` (LZMA2) |
| --- | --- | --- | --- |
| **SourceTree** (36.28 MB, 1,250 files) | **5.2x** pack / **1.8x** unpack / **9.3x smaller** *(solid sort)* | **21.2x** pack / **2.7x** unpack / **11.0x smaller** | **102.7x** pack / **2.4x** unpack *(0.76 vs 0.52 MB)* |
| **Big100MB_Rep** (100 MB) | **0.94x** pack *(with XXH64)* / **1.00x** unpack / **-3% size** | **17.5x** pack / **2.0x** unpack / **smaller** | **168.7x** pack / **2.2x** unpack *(0.05 vs 0.04 MB)* |
| **Big100MB_Real** (100 MB) | **1.56x** pack / **1.14x** unpack / **2.7x smaller** | **23.2x** pack / **1.5x** unpack *(1.17 vs 0.31 MB)* | **128.6x** pack / **1.9x** unpack *(1.17 vs 0.45 MB)* |
| **Mixed60MB** (51.77 MB, 765 files) | **3.0x** pack (`--seekable`: **4.2x**) / **2.0x** unpack / **-3.5 MB** | **21.3x** pack (`--seekable`: **30.2x**) / **2.7x** unpack / **-4.3 MB** | **63.0x** pack (`--seekable`: **89.5x**) / **2.0x** unpack *(30.75 vs 30.52 MB)* |

---

## 3. Detailed Dataset Measurements

### 3.1. `SourceTree` (36.28 MB, 1,250 `.c/.h/.S` files: 10 module copies of `zstd`/`libdeflate` sources)

| Tool | Pack (s) | Pack (MB/s) | Unpack (s) | Unpack (MB/s) | Archive (MB) | Ratio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **`farc .tar.zst` (`-l 3`)** | **0.085** | **427.6** | **0.366** | **99.1** | **0.76** | **2.1%** |
| **`farc .tar.zst` (`--seekable`)** | **0.086** | **420.9** | **0.376** | **96.4** | **1.29** | **3.5%** |
| **`farc .zip` (Zstd m93 `-l 3`)** | **0.162** | **223.5** | **0.273** | **133.1** | 9.44 | 26.0% |
| **`farc .zip` (Deflate `-l 6`)** | **0.237** | **152.9** | **0.282** | **128.8** | 8.95 | 24.7% |
| **`farc .zip` (Deflate `-l 1`)** | 0.239 | 152.1 | 0.308 | 117.7 | 9.93 | 27.4% |
| `7-Zip .zip` (`-mx=1`) | 0.353 | 102.9 | 1.114 | 32.6 | 9.33 | 25.7% |
| `Win tar.exe .tar.zst` | 0.441 | 82.3 | 0.665 | 54.5 | 7.04 | 19.4% |
| `WinRAR .rar` (RAR5) | 1.799 | 20.2 | 0.986 | 36.8 | 8.34 | 23.0% |
| `Win tar.exe .zip` | 1.808 | 20.1 | 0.786 | 46.2 | 9.02 | 24.9% |
| `7-Zip .zip` (`-mx=5`) | 1.919 | 18.9 | 1.168 | 31.1 | 8.72 | 24.0% |
| `WinRAR .zip` (`-afzip`) | 2.033 | 17.8 | 2.029 | 17.9 | 8.86 | 24.4% |
| `7-Zip .7z` (LZMA2) | 8.728 | 4.2 | 0.877 | 41.4 | **0.52** | **1.4%** |

### 3.2. `Big100MB_Real` (100.00 MB, 1 file: randomly sampled 4 KB C-source slices from `zstd_compress.c`)

| Tool | Pack (s) | Pack (MB/s) | Unpack (s) | Unpack (MB/s) | Archive (MB) | Ratio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **`farc .tar.zst` (`-l 3`)** | **0.124** | **805.8** | **0.103** | **968.7** | **1.17** | **1.2%** |
| **`farc .zip` (Zstd m93 `-l 3`)** | **0.141** | **710.1** | 0.214 | 467.7 | 3.21 | 3.2% |
| **`farc .tar.zst` (`--seekable`)** | **0.152** | **657.8** | **0.103** | **971.5** | 4.99 | 5.0% |
| **`farc .zip` (Deflate `-l 1`)** | **0.185** | **541.7** | **0.272** | **368.0** | 24.77 | 24.8% |
| `Win tar.exe .tar.zst` | 0.193 | 517.1 | 0.117 | 858.3 | 3.18 | 3.2% |
| **`farc .zip` (Deflate `-l 6`)** | **0.403** | **248.0** | **0.244** | **410.3** | 21.94 | 21.9% |
| `WinRAR .zip` (`-afzip`) | 2.043 | 48.9 | 1.029 | 97.2 | 21.46 | 21.5% |
| `7-Zip .zip` (`-mx=1`) | 2.206 | 45.3 | 0.654 | 152.8 | 22.70 | 22.7% |
| `WinRAR .rar` (RAR5) | 2.881 | 34.7 | 0.159 | 629.9 | **0.31** | **0.3%** |
| `Win tar.exe .zip` | 5.102 | 19.6 | 0.433 | 230.9 | 21.63 | 21.6% |
| `7-Zip .7z` (LZMA2) | 15.941 | 6.3 | 0.197 | 508.9 | 0.45 | 0.5% |
| `7-Zip .zip` (`-mx=5`) | 16.005 | 6.2 | 0.614 | 162.9 | 20.79 | 20.8% |

### 3.3. `Big100MB_Rep` (100.00 MB, 1 file: repeated 1 MB x 100 synthetic JSONL log)

| Tool | Pack (s) | Pack (MB/s) | Unpack (s) | Unpack (MB/s) | Archive (MB) | Ratio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **`farc .tar.zst` (`--seekable`)** | **0.082** | **1220.9** | 0.090 | 1112.6 | 2.04 | 2.0% |
| `Win tar.exe .tar.zst` *(no XXH64)* | **0.082** | **1225.6** | **0.081** | **1242.1** | 0.05 *(53 KB)* | 0.05% |
| **`farc .tar.zst` (`-l 3`, XXH64)** | **0.087** | **1143.5** | **0.081** | **1236.0** | **0.05** *(51 KB)* | **0.05%** |
| **`farc .zip` (Zstd m93 `-l 3`)** | 0.103 | 970.0 | 0.172 | 579.9 | 0.43 | 0.4% |
| **`farc .zip` (Deflate `-l 1`)** | 0.117 | 851.7 | 0.196 | 511.4 | 11.22 | 11.2% |
| **`farc .zip` (Deflate `-l 6`)** | **0.286** | **349.4** | **0.171** | **585.9** | **7.49** | **7.5%** |
| `7-Zip .zip` (`-mx=1`) | 0.829 | 120.7 | 0.360 | 277.9 | 10.09 | 10.1% |
| `WinRAR .rar` (RAR5) | 1.521 | 65.7 | 0.164 | 609.9 | 0.06 | 0.06% |
| `WinRAR .zip` (`-afzip`) | 2.044 | 48.9 | 1.025 | 97.5 | 7.89 | 7.9% |
| `Win tar.exe .zip` | 2.492 | 40.1 | 0.211 | 473.6 | 8.28 | 8.3% |
| `7-Zip .zip` (`-mx=5`) | 10.037 | 10.0 | 0.334 | 299.4 | 8.98 | 9.0% |
| `7-Zip .7z` (LZMA2) | 14.677 | 6.8 | 0.181 | 551.9 | **0.04** | **0.04%** |

### 3.4. `Mixed60MB` (51.77 MB, 765 files: 6 source modules + 30 MB random binary)

| Tool | Pack (s) | Pack (MB/s) | Unpack (s) | Unpack (MB/s) | Archive (MB) | Ratio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **`farc .tar.zst` (`--seekable`)** | **0.107** | **484.0** | **0.307** | **168.5** | 30.97 | 59.8% |
| **`farc .tar.zst` (`-l 3`)** | **0.152** | **340.7** | **0.340** | **152.4** | **30.75** | **59.4%** |
| **`farc .zip` (Zstd m93 `-l 3`)** | 0.184 | 280.9 | **0.228** | **227.0** | 35.67 | 68.9% |
| **`farc .zip` (Deflate `-l 1`)** | 0.248 | 209.0 | 0.230 | 224.9 | 35.96 | 69.5% |
| **`farc .zip` (Deflate `-l 6`)** | 0.398 | 130.0 | **0.190** | **273.0** | 35.37 | 68.3% |
| `Win tar.exe .tar.zst` | 0.451 | 114.9 | 0.684 | 75.7 | 34.23 | 66.1% |
| `7-Zip .zip` (`-mx=1`) | 0.573 | 90.3 | 1.185 | 43.7 | 35.60 | 68.8% |
| `7-Zip .zip` (`-mx=5`) | 1.339 | 38.7 | 0.802 | 64.6 | 35.23 | 68.1% |
| `WinRAR .zip` (`-afzip`) | 2.087 | 24.8 | 2.034 | 25.5 | 35.32 | 68.2% |
| `Win tar.exe .zip` | 2.105 | 24.6 | 0.642 | 80.6 | 35.44 | 68.5% |
| `WinRAR .rar` (RAR5) | 3.233 | 16.0 | 0.914 | 56.6 | 35.00 | 67.6% |
| `7-Zip .7z` (LZMA2) | 9.576 | 5.4 | 0.679 | 76.2 | **30.52** | **59.0%** |

---

## 4. Zero-Unpack Inspection Workflows (0 Bytes Written to Disk)

| Operation | Time (s) | Effective Throughput | Disk Writes | Notes |
| --- | ---: | ---: | ---: | --- |
| **`farc grep --json`** (36.3 MB `.zip`, 1,250 files) | **0.057** | **632 MB/s** | **0 bytes** | 34.8x faster than unpack + PS search |
| **`farc grep --json`** (36.3 MB Seekable `.tar.zst`) | **0.058** | **621 MB/s** | **0 bytes** | 34.2x faster than unpack + PS search |
| Baseline: `7z x` to disk + PowerShell `Select-String` | 1.985 | 18 MB/s | 36.3 MB | Writes temp files |
| **`farc cat --lines 1:50 --json`** (1 file from 36.3 MB `.zip`) | **0.041** | O(1) | **0 bytes** | Token-budgeted line slice |
| **`farc t`** (100 MB Seekable `.zst`, 4 cores) | **0.069** | **1,452 MB/s** | **0 bytes** | 4-thread parallel XXH64 verify |
| **`farc grep --json`** (100 MB Seekable `.zst`) | **0.041** | **2,435 MB/s** | **0 bytes** | Streaming search with exact line numbers |

---

## 5. Profiling & Optimization Progression (`v0.1` -> `v1.0.0`)

| Iteration | Key Changes | `.exe` Size | `SourceTree .tar.zst` (pack / unpack / size) | `Big100MB_Rep .tar.zst` (pack / unpack / size) | Profiling Takeaway |
| --- | --- | ---: | --- | --- | --- |
| **v0.1** | `-O3` everywhere, 4 MB buffers, unsorted TAR | 928.0 KB | 0.229s / 0.644s / 6.97 MB | 0.162s / 0.118s / 0.35 MB | 4 MB buffers thrash 6 MB L3; small overlap breaks 1 MB repeats |
| **v0.2 (exp)** | `windowLog=27` (128 MB) + LDM + `SetEndOfFile` | 651.0 KB | - | 0.229s / 0.163s / 0.05 MB | 128 MB window adds ~100 ms zero-page faults; `SetEndOfFile` adds +40 ms NTFS VDL zero-fill |
| **v0.3 (exp)** | `MapViewOfFile` on 100 MB raw input | 575.0 KB | - | 0.165s / 0.100s / 0.05 MB | `MapViewOfFile` on raw 100 MB input incurs ~25,600 4 KB soft page faults (+50 ms); helps on compressed reads |
| **v1.0.0** | Full Zstd `1..19` (`-O3`/`-Os`), default `windowLog=23`, `overlapLog=7`, extension+basename sort, async double-buffered I/O, parallel Win32 pools, runtime BMI2, `--seekable` | **742.0 KB** | **0.085s / 0.366s / 0.76 MB** | **0.087s / 0.081s / 0.05 MB** | Best L3 cache / parallelism balance without stripping any codecs |
