---
name: farc-archiver
description: >-
  Fast (~27 ms startup), zero-DLL Windows CLI archiver (`farc.exe` v1.2.0) for
  .zip (including PK-based .docx, .xlsx, .pptx, .whl, .jar, .apk, .epub),
  .tar.zst, .zst, .tar.gz/.tgz, .gz (unlimited streaming), and .tar. Supports
  --json, --glob, grep -C context lines, --sha256, multi-core Seekable .zst
  grep, and single-process NDJSON `farc batch`. Use instead of slow PowerShell
  Compress-Archive/Expand-Archive or one-off Python archive scripts on Windows.
---

# farc: Windows Agent CLI Archiver (`v1.2.0`)

`farc.exe` is installed on `PATH` (`C:\Users\Mikhail\farc\farc.exe`, 786.5 KB, zero external DLLs, ~27 ms cold launch).

## Supported Formats & Hidden Superpowers

| Format | Create (`a`) | Read / List / Cat / Grep / Extract | Streaming / Size Notes |
| --- | --- | --- | --- |
| `.zip` (Deflate / Zstd m93 / Store) | Parallel (`libdeflate` + 1 MB chunks) | Parallel mmap (`l`, `t`, `x`, `cat`, `grep`) | ZIP64 >4 GiB & >65,535 files verified |
| `.docx`, `.xlsx`, `.pptx`, `.whl`, `.jar`, `.apk`, `.epub` | — | **Auto-detected via `PK` magic!** | Instant zero-unpack `l`, `cat`, `grep` inside Office/Java/Python packages |
| `.tar.zst` / `.tzst` / `.zst` | MT Zstd or `--seekable` | Streaming + **worker-parallel `--seekable` grep** | Any size (multi-GB streaming, bounded RAM) |
| `.tar.gz` / `.tgz` / `.gz` | Parallel RFC 1952 (`pigz`-style, any size) | Hybrid AVX2 (<=16 MB) + **unlimited streaming RFC 1952** | **Any size (bounded ~320 KB RAM, multi-member)** |
| `.tar` | Streaming | Streaming (`ustar` magic auto-detected) | Any size |

## Decision Rule: `farc` vs Python vs `7z` / `tar`

- **Use `farc` (default for CLI archive tasks):** quick listing (`l`), zero-unpack `grep -C N` / `cat --lines`, PK-magic `.docx`/`.xlsx`/`.whl`/`.jar` inspection, selective `--glob` extraction with `--sha256`, repo snapshots with `--code` / nested `.gitignore`, archive integrity / Zip-Slip / NTFS case-collision safety, and **all `.zst` / `.tar.zst` / `.tar.gz` / `.gz` CLI workflows**.
- **Use `farc batch` for 3+ archive commands in one turn:** pipe NDJSON string arrays (one command per line) to `farc batch` so all commands execute inside a **single `farc.exe` process** (zero repeated `CreateProcessW` overhead, automatic JSON output per line).
- **Stay in Python `zipfile`/`tarfile` (skip `subprocess` to `farc`)** ONLY when you are *already* writing an in-process Python data-processing script operating on small `.zip`/`.tar.gz` files.
- **Use `C:\Program Files\7-Zip\7z.exe` directly** for `.7z`, `.rar`, `.xz`, `.bz2`, or encrypted ZIPs (not on `PATH`; do not waste a turn trying `farc` on unsupported formats).

## Rules for AI Agents

1. **Always pass `--json`** (or use `farc batch`, which enforces JSON automatically); on failures `stdout` returns `{"ok":false,"error":"<exact diagnostic>"}` with **zero `stderr` output** (safe under PowerShell `$ErrorActionPreference = 'Stop'`).
2. **Never unpack an archive just to inspect or search it:**
   - List with caps & filters: `farc l --json --max 50 --glob "*.py" archive.zip`
   - Parallel zero-unpack **literal substring** grep (`-i` for case-insensitive; **not regex**!) with context lines on archives (`.zip`/`.tar.*`):
     `farc grep --json -C 1 --glob "*.c" archive.zip "ERROR_CODE"`
   - Exact line slices (also use when a `grep` line was truncated at 400 bytes, or for context inside single-file `.zst`/`.gz`):
     `farc cat --lines 1:80 --json archive.zip path/to/file.c`
3. **Always pass `-o <dir>` for extraction (`farc x`).** Stray positional args without `-o` are rejected (`exit 1`) so files never spill into CWD.
4. **Use `--glob <pattern>` + `--sha256`** for selective extraction + instant C11 SHA-256 hashes (no slow PowerShell `Get-FileHash` needed!):
   `farc x --json --sha256 --glob "*.png" big.tar.gz -o ./out`
5. **Always pass `--code` (or `--gitignore`) when packing repositories** so `.git/`, `node_modules/`, `.venv/`, `target/`, and nested `.gitignore` rules are excluded automatically.
6. **Use `--seekable`** on large `.zst` / `.tar.zst` logs for multi-core parallel verify and worker-parallel `grep`.

## Caveats & Fallback Boundaries

- **In-memory ZIP `cat` / `grep` / `t` cap:** Single ZIP entries >512 MB cannot be buffered in `cat`/`grep`/`t` (real extraction `farc x` handles multi-GB ZIP64 entries via file-backed mapping).
- **Unsupported formats:** `.7z`, `.rar`, `.xz`, `.bz2`, `.iso`, password-encrypted ZIPs, multi-volume archives → go straight to `C:\Program Files\7-Zip\7z.exe`.
- **`grep` limits:** literal substring match only (not regex); each matched `text` line is capped at **400 bytes** (fetch the full line via `farc cat --lines L:L --json` if needed); `-C N` (`before`/`after`) applies to multi-file archives (`.zip`, `.tar.*`), while single-file `.zst`/`.gz` emits `{"line":N,"text":"..."}` only.
- **Untrusted archives:** Hardened against Zip-Slip (`../`), NTFS junctions/reparse points, NTFS ADS (`:`), Win32 reserved names (`NUL`/`CON`), NTFS case-collision races, and 55M-exec `libFuzzer` bugs — still extract unknown third-party archives into an isolated temp directory.

## JSON Output Schemas (`--json` / `farc batch`)

All JSON responses are single-line NDJSON objects on `stdout` with **0 bytes on `stderr`**:

- **Error (any command):** `{"ok":false,"error":"<exact diagnostic>"}`
- **`a --json`:** `{"ok":true,"command":"a","format":"...","archive":"...","dry_run":bool,"seekable":bool,"entries":N,"skipped_entries":M,"bytes_in":B,"bytes_out":B,"ratio_pct":R,"elapsed_ms":ms,"throughput_mbps":S}` *(note: `entries` includes directory entries; filter `is_dir == false` in `l --json` if you need file-only count)*
- **`t --json`:** `{"ok":true,"command":"t","archive":"...","elapsed_ms":ms}`
- **`x --json` (`--sha256` adds `files`):** `{"ok":true,"command":"x","archive":"...","out_dir":"...","files":[{"name":"rel/path","path":"disk\\path","size":N,"sha256":"<64-hex>"}],"elapsed_ms":ms}`
- **`l --json`:** `{"ok":true,"format":"...","archive":"...","total_entries":N,"shown_entries":K,"truncated":bool,"total_raw_bytes":B,"entries":[{"name":"...","is_dir":bool,"size":N}]}` *(no `elapsed_ms`; `.zip` also adds `total_packed_bytes` and per-entry `packed`/`method`)*
- **`cat --json`:**
  - Archive (`.zip`/`.tar.*`): `{"ok":true,"file":"...","size":N,"returned_bytes":K,"line_start":A,"line_end":B,"total_lines":T,"content":"..."}` *(line fields present when `--lines` is set)*
  - Single-file (`.zst`/`.gz`): `{"ok":true,"file":"...","returned_bytes":K,"content":"..."}`
- **`grep --json`:**
  - Archive (`.zip`/`.tar.*`, `-C N` adds `before`/`after`): `{"ok":true,"format":"...","archive":"...","pattern":"...","matches":[{"file":"...","line":123,"text":"...","before":[...],"after":[...]}],"matches_found":N,"files_scanned":M,"truncated":bool,"elapsed_ms":ms}`
  - Single-file (`.zst`/`.gz`): `{"ok":true,"format":"zst|gz","seekable":bool,"archive":"...","pattern":"...","matches":[{"line":123,"text":"..."}],"matches_found":N,"truncated":bool,"elapsed_ms":ms}`

## Quick Reference

```powershell
# Single-process batch mode (1 CreateProcessW! Use ConvertTo-Json so Windows '\' paths escape safely)
$cmds = @(
  (@("grep","-C","1","--glob","*.c","C:\work\repo.zip","FAULT_CODE") | ConvertTo-Json -Compress),
  (@("a","--code","C:\work\clean.tar.gz","C:\work\repo")              | ConvertTo-Json -Compress),
  (@("x","--sha256","--glob","*.png","C:\work\b.tar.gz","-o","C:\work\out") | ConvertTo-Json -Compress),
  (@("grep","C:\work\telemetry_100mb.jsonl.zst","REACTOR_SCRAM")      | ConvertTo-Json -Compress)
) -join "`n"
$results = ($cmds | farc batch) | ForEach-Object { $_ | ConvertFrom-Json }

# Standalone CLI examples (use full path C:\Users\Mikhail\farc\farc.exe if an older shell lacks PATH)
farc a --code --dry-run --json snapshot.tar.zst ./repo
farc l --json --max 50 --glob "*.xml" report.docx
farc grep --json -C 1 --glob "*.c" repo.zip "FAULT_CODE"
farc x --json --sha256 --glob "*.png" release.tar.gz -o ./extracted_pngs
farc t --json huge_550mb.log.gz
```
