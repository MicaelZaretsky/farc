---
name: farc-archiver
description: >-
  Fast (~27 ms startup), zero-DLL Windows CLI archiver (`farc.exe`) for .zip
  (including PK-based .docx, .xlsx, .pptx, .whl, .jar, .apk, .epub), .tar.zst,
  .zst, .tar.gz/.tgz, .gz, and .tar. Use whenever creating, testing, listing,
  selectively extracting (--glob), or zero-unpack inspecting (cat --lines,
  parallel grep --json) archives on Windows instead of slow PowerShell
  Compress-Archive/Expand-Archive or Python zipfile scripts.
---

# farc: Windows Agent CLI Archiver (`v1.1.0`)

`farc.exe` is installed on `PATH` (`C:\Users\Mikhail\farc\farc.exe`, 755.5 KB, zero external DLLs, ~27 ms cold launch). Prefer `farc` over PowerShell `Compress-Archive`/`Expand-Archive`, `tar.exe`, or one-off Python `zipfile` scripts for supported formats.

## Supported Formats & Hidden Superpowers

| Format | Create (`a`) | Read / List / Cat / Grep / Extract | Streaming / Size Notes |
| --- | --- | --- | --- |
| `.zip` (Deflate / Zstd m93 / Store) | Parallel (`libdeflate` + 1 MB chunks) | Parallel mmap (`l`, `t`, `x`, `cat`, `grep`) | ZIP64 >4 GiB & >65,535 files verified |
| `.docx`, `.xlsx`, `.pptx`, `.whl`, `.jar`, `.apk`, `.epub` | — | **Auto-detected via `PK` magic!** | Instant zero-unpack `l`, `cat`, `grep` inside Office/Java/Python packages |
| `.tar.zst` / `.tzst` / `.zst` | MT Zstd or `--seekable` | Streaming + parallel `--seekable` decode | **Any size (multi-GB streaming, bounded RAM)** |
| `.tar.gz` / `.tgz` / `.gz` | Parallel RFC 1952 (`pigz`-style, any size) | Multi-member `libdeflate` AVX2 | **Read capped at 512 MB uncompressed** (see Caveats below!) |
| `.tar` | Streaming | Streaming (`ustar` magic auto-detected) | Any size |

## Decision Rule: `farc` vs Python vs `7z` / `tar`

- **Use `farc` (default for CLI archive tasks):** quick listing/inspection (`l`), zero-unpack `grep` / `cat --lines`, PK-magic `.docx`/`.xlsx`/`.whl`/`.jar` inspection, selective `--glob` extraction, repo snapshots with `--code` / nested `.gitignore`, archive integrity / Zip-Slip / NTFS case-collision safety, and **all `.zst` / `.tar.zst` workflows** (Windows Python stdlib lacks `zstandard`, and `farc` streams/greps 100 MB Seekable `.zst` ~3x faster than `7z -so`).
- **Stay in Python `zipfile`/`tarfile` (skip `subprocess` to `farc`)** ONLY when you are *already* writing an in-process Python data-processing script operating on small `.zip`/`.tar.gz` files (avoids subprocess overhead; still call `farc` for `.zst` or nested `.gitignore` packing).
- **Use `7z.exe` / `tar.exe` directly** for `.7z`, `.rar`, `.xz`, `.bz2`, encrypted ZIPs, or reading `.gz`/`.tar.gz` larger than **512 MB uncompressed** (do not waste a turn trying `farc` on unsupported formats).
- **Batch independent `farc --json` calls** into a single shell command whenever inspecting multiple archives to minimize LLM turns.

## Rules for AI Agents

1. **Always pass `--json`** so output is structured and compact; on failures `stdout` returns `{"ok":false,"error":"<exact diagnostic>"}` so you rarely need to parse `stderr`.
2. **Never unpack an archive just to inspect or search it:**
   - List with caps & filters: `farc l --json --max 50 --glob "*.py" archive.zip`
   - Read exact line slices: `farc cat --lines 1:80 --json archive.zip path/to/file.c`
   - Parallel zero-unpack grep: `farc grep -i --max 20 --glob "*.json" --json archive.tar.gz "timeout"`
3. **Always pass `-o <dir>` for extraction (`farc x`).** Passing a positional output directory without `-o` is rejected on purpose (`exit 1`) so files never spill into the current working directory.
4. **Use `--glob <pattern>` for selective extraction** instead of unpacking huge archives just to get 1–2 binary files:
   `farc x --json --glob "*.pdf" big.zip -o ./out`
5. **Always pass `--code` (or `--gitignore`) when packing a repository** so `.git/`, `node_modules/`, `.venv/`, `target/`, and nested `.gitignore` rules are excluded automatically. Preview first with `--dry-run --json`.
6. **Use `--seekable` when archiving large logs** (`.zst` / `.tar.zst`) for multi-core parallel verify and ~2.4 GB/s zero-unpack `grep`.

## Caveats & When to Fall Back (Read Carefully!)

- **`.gz` / `.tar.gz` / `.tgz` 512 MB uncompressed read limit:** Because `libdeflate` is a whole-buffer decoder, reading/listing/extracting `.gz` and `.tar.gz` decompresses the full gzip stream into RAM (strictly capped at **512 MB uncompressed** to prevent OOM bombs; fast up to hundreds of MB, but if you only need an early entry from a multi-hundred-MB `.tar.gz`, streaming `tar.exe` can exit sooner).
  - If `farc` returns `"gzip uncompressed size exceeds 512 MB in-memory limit"`, fall back to `tar.exe -xzf` or streaming Python `gzip`.
  - When **creating** new multi-GB archives for later searching, prefer `.tar.zst --seekable` or `.zst --seekable` (streams at any size with bounded RAM) instead of `.gz`.
- **In-memory `cat` / `grep` / `t` ZIP cap:** Single ZIP entries >512 MB cannot be buffered in `cat`/`grep`/`t` (real extraction `farc x` handles multi-GB ZIP64 entries via file-backed mapping).
- **Unsupported formats:** `.7z`, `.rar`, `.xz`, `.bz2`, `.iso`, password-encrypted ZIPs, multi-volume archives → fall back to `7z.exe` or `tar.exe`.
- **Untrusted archives:** Hardened against Zip-Slip (`../`), NTFS junctions/reparse points, NTFS ADS (`:`), Win32 reserved names (`NUL`/`CON`), NTFS case-collision races, and 55M-exec `libFuzzer` bugs — still extract unknown third-party archives into an isolated temp directory.

## Quick Reference

```powershell
# Preview and pack a code repository cleanly
farc a --code --dry-run --json snapshot.tar.zst ./repo
farc a --code --json snapshot.tar.zst ./repo
farc a --code --json release.zip ./repo
farc a --code --json release.tar.gz ./repo

# Inspect .zip, .tar.gz, .tar.zst, .tar, or Office/Python packages (.docx/.xlsx/.whl)
farc l --json --max 50 --glob "*.xml" report.docx
farc cat --lines 1:80 --json report.docx word/document.xml
farc grep -i --max 20 --glob "*.py" --json pkg.whl "requests"

# Selective extraction (always use -o <dir>)
farc x --json --glob "docs/*.md" release.tar.gz -o ./extracted_docs

# Multi-GB streaming logs (prefer --seekable .zst over .gz)
farc a --seekable --json app.jsonl.zst ./app.jsonl
farc grep --max 10 --json app.jsonl.zst '\"status\":500'
farc cat --lines 50000:50020 --json app.jsonl.zst

# Verify integrity
farc t --json release.zip
```
