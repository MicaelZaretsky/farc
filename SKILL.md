---
name: farc-archiver
description: >-
  Fast zero-DLL Windows CLI archiver for .zip, .tar.zst, and .zst with
  agent-friendly JSON output, --code/--gitignore filtering, Seekable Zstd,
  and zero-unpack cat/grep directly inside compressed archives.
---

# farc: Agent CLI Skill

Use `farc.exe` instead of `7z`, `tar`, or PowerShell `Compress-Archive`/`Expand-Archive` when you need fast archiving, safe non-interactive execution, structured JSON responses, or zero-unpack inspection of compressed files.

## Rules for AI Agents

1. **Always pass `--json`** so output is structured, compact, and easy to parse without burning context tokens.
2. **Never unpack an archive just to read or search a file:** use `farc l --json --max 50`, `farc cat --lines A:B --json`, and `farc grep --max 20 --json` directly in memory (0 bytes written to disk).
3. **Always pass `--code` (or `--gitignore`) when archiving a repository** so `.git/`, `node_modules/`, `.venv/`, `target/`, and `.gitignore` entries are skipped automatically.
4. **Use `--dry-run --json`** before creating large archives to inspect entry count and total bytes first.
5. **Use `--seekable`** on large `.tar.zst` / `.zst` log archives to enable multi-core parallel verify and ~2.4 GB/s compressed `grep`.

## Quick Reference

```powershell
# Preview what will be packed (0 bytes written)
farc.exe a --code --dry-run --json backup.tar.zst ./repo

# Pack a code repository cleanly (fast solid .tar.zst)
farc.exe a --code --json backup.tar.zst ./repo

# Pack a standard .zip (parallel libdeflate, 100% compatible with Explorer/7-Zip/WinRAR)
farc.exe a --code --json release.zip ./repo

# Create a seekable compressed log archive (parallel decode + fast grep)
farc.exe a --seekable --json logs.jsonl.zst ./logs.jsonl

# Inspect archive contents with a token-safe entry cap
farc.exe l --json --max 50 backup.zip

# Read a specific line range directly from an archive (zero disk I/O)
farc.exe cat --lines 1:80 --json backup.zip repo/src/main.c

# Search inside a compressed archive without extracting (multi-threaded, skips binaries)
farc.exe grep -i --max 20 --json backup.zip "NullReferenceException"
farc.exe grep --max 10 --json logs.jsonl.zst '\"status\":500'

# Verify archive integrity or extract
farc.exe t --json backup.tar.zst
farc.exe x --json backup.zip -o ./restored
```
