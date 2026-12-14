#include "common.h"
#include "zip_engine.h"
#include "tarzst_engine.h"
#include <shellapi.h>
#include <ctype.h>

typedef enum {
    FMT_UNKNOWN = 0,
    FMT_ZIP,
    FMT_TARZST,
    FMT_ZST,
    FMT_TARGZ,
    FMT_GZ,
    FMT_TAR
} farc_format;

static bool ends_with_ci(const char *s, const char *suffix) {
    size_t sl = strlen(s), sufl = strlen(suffix);
    if (sl < sufl) return false;
    return _stricmp(s + sl - sufl, suffix) == 0;
}

static farc_format detect_format_by_name(const char *path) {
    if (ends_with_ci(path, ".zip")) return FMT_ZIP;
    if (ends_with_ci(path, ".tar.zst") || ends_with_ci(path, ".tzst")) return FMT_TARZST;
    if (ends_with_ci(path, ".zst")) return FMT_ZST;
    if (ends_with_ci(path, ".tar.gz") || ends_with_ci(path, ".tgz")) return FMT_TARGZ;
    if (ends_with_ci(path, ".gz")) return FMT_GZ;
    if (ends_with_ci(path, ".tar")) return FMT_TAR;
    return FMT_UNKNOWN;
}

static farc_format detect_format_by_magic(const char *path) {
    wchar_t *w = farc_utf8_to_wide_path(path);
    if (!w) return FMT_UNKNOWN;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return FMT_UNKNOWN;
    uint8_t magic[265];
    memset(magic, 0, sizeof(magic));
    DWORD got = 0;
    ReadFile(h, magic, (DWORD)sizeof(magic), &got, NULL);
    CloseHandle(h);
    if (got >= 4) {
        if (magic[0] == 'P' && magic[1] == 'K') return FMT_ZIP;
        if ((magic[0] == 0x28 && magic[1] == 0xB5 && magic[2] == 0x2F && magic[3] == 0xFD) ||
            (magic[0] == 0x5E && magic[1] == 0x2A && magic[2] == 0x4D && magic[3] == 0x18)) {
            return ends_with_ci(path, ".tar.zst") || ends_with_ci(path, ".tzst")
                ? FMT_TARZST : FMT_ZST;
        }
        if (magic[0] == 0x1F && magic[1] == 0x8B) {
            return ends_with_ci(path, ".tar.gz") || ends_with_ci(path, ".tgz")
                ? FMT_TARGZ : FMT_GZ;
        }
    }
    if (got >= 262 && memcmp(magic + 257, "ustar", 5) == 0) {
        return FMT_TAR;
    }
    return FMT_UNKNOWN;
}

static bool parse_line_range(const char *s, uint64_t *start, uint64_t *end) {
    const char *colon = strchr(s, ':');
    if (!colon) colon = strchr(s, '-');
    if (!colon) {
        uint64_t v = strtoull(s, NULL, 10);
        *start = v;
        *end = v;
        return v > 0;
    }
    *start = (colon > s) ? strtoull(s, NULL, 10) : 1;
    *end = (colon[1] != '\0') ? strtoull(colon + 1, NULL, 10) : 0;
    return true;
}

static void print_help(void) {
    printf(
        "farc %s - Ultra-Fast AI-Native Archiver (libdeflate AVX2 + Full Zstandard MT/Seekable)\n\n"
        "Usage:\n"
        "  farc a [options] <archive> <input1> [input2 ...]   Create archive\n"
        "  farc x [options] <archive> [-o <outdir>]           Extract archive\n"
        "  farc l [options] <archive>                         List contents\n"
        "  farc t [options] <archive>                         Test integrity\n"
        "  farc cat [options] <archive> [<entry>]             Zero-unpack file read to stdout\n"
        "  farc grep [options] <archive> <pattern>            Zero-unpack parallel search inside archive\n"
        "  farc batch                                         NDJSON stdin mode: 1 JSON string-array cmd/line\n\n"
        "Formats:\n"
        "  .zip                Standard ZIP (parallel AVX2 libdeflate + parallel chunks, ZIP64, UTF-8)\n"
        "                      (also auto-detects PK-based .docx/.xlsx/.pptx/.whl/.jar/.apk/.epub)\n"
        "  .tar.zst / .tzst    Streaming TAR + full Zstd (levels 1..19, solid sort, optional --seekable)\n"
        "  .zst                Single-file Zstandard (monolithic MT or --seekable parallel decode/grep)\n"
        "  .tar.gz / .tgz      TAR + parallel RFC 1952 Gzip (unlimited streaming decode, bounded RAM)\n"
        "  .gz                 Single-file parallel RFC 1952 Gzip (unlimited streaming decode, multi-member)\n"
        "  .tar                Uncompressed streaming TAR (any size)\n\n"
        "Options:\n"
        "  -l <N>              Compression level (ZIP/GZ: 0..12 [def 6], ZST: 1..19 [def 3])\n"
        "  -m <method>         ZIP method: deflate (default), zstd (method 93), store\n"
        "  -t <N>              Worker threads (default: %d logical cores)\n"
        "  -o <dir>            Output directory for extract (default: current dir)\n"
        "  --glob <pattern>    Filter entries in 'l', 'grep', or selective 'x' (e.g. \"*.py\")\n"
        "  -C, --context <N>   Include N context lines before/after each 'grep' match\n"
        "  --sha256            Compute SHA-256 hex digest for each extracted file ('x --json')\n"
        "  --seekable          Write official Zstd Seekable Format (parallel decode + parallel grep)\n"
        "  --gitignore, --code Skip .git, node_modules, .venv, target & nested .gitignore rules\n"
        "  --dry-run           Scan inputs and report plan without writing archive\n"
        "  --json              Machine-readable structured JSON output (AI-agent friendly)\n"
        "  --lines <A:B>       Line range for 'cat' (1-based inclusive, e.g. --lines 10:50)\n"
        "  --max <N>           Limit entries ('l') or matches ('grep') for token budgets\n"
        "  -i                  Case-insensitive search for 'grep'\n"
        "  -q                  Quiet mode\n"
        "  -h, --help, --version\n",
        FARC_VERSION, farc_get_cpu_count());
}

static void emit_json_error(const char *msg) {
    farc_emit_json_error(msg);
}

static int farc_dispatch(int argc, char **argv, bool in_batch) {
    farc_clear_error();
    farc_set_quiet_stderr(in_batch);
    if (argc < 2) {
        if (in_batch) emit_json_error("empty batch command");
        else print_help();
        return 1;
    }

    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        print_help();
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0) {
        printf("farc %s\n", FARC_VERSION);
        return 0;
    }

    enum { CMD_NONE, CMD_ADD, CMD_EXTRACT, CMD_LIST, CMD_TEST, CMD_CAT, CMD_GREP } cmd = CMD_NONE;
    if (strcmp(argv[1], "a") == 0)         cmd = CMD_ADD;
    else if (strcmp(argv[1], "x") == 0)    cmd = CMD_EXTRACT;
    else if (strcmp(argv[1], "l") == 0)    cmd = CMD_LIST;
    else if (strcmp(argv[1], "t") == 0)    cmd = CMD_TEST;
    else if (strcmp(argv[1], "cat") == 0)  cmd = CMD_CAT;
    else if (strcmp(argv[1], "grep") == 0) cmd = CMD_GREP;
    else {
        farc_set_error("unknown command '%s' (use a, x, l, t, cat, grep, batch)", argv[1]);
        if (in_batch) emit_json_error("unknown command");
        else fprintf(stderr, "farc: unknown command '%s' (use a, x, l, t, cat, grep, batch)\n", argv[1]);
        return 1;
    }

    farc_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.level = -1;
    opts.zip_method = FARC_ZIP_DEFLATE;

    const char *out_dir = ".";
    const char **pos_args = (const char **)malloc((size_t)argc * sizeof(char *));
    if (!pos_args) return 1;
    int n_pos = 0;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-q") == 0) {
            opts.quiet = 1;
        } else if (strcmp(argv[i], "--json") == 0) {
            opts.json_mode = 1;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            opts.dry_run = 1;
        } else if (strcmp(argv[i], "--gitignore") == 0 || strcmp(argv[i], "--code") == 0) {
            opts.use_gitignore = 1;
        } else if (strcmp(argv[i], "--seekable") == 0) {
            opts.seekable = 1;
        } else if (strcmp(argv[i], "--sha256") == 0) {
            opts.emit_sha256 = 1;
        } else if (strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "--ignore-case") == 0) {
            opts.ignore_case = 1;
        } else if ((strcmp(argv[i], "-C") == 0 || strcmp(argv[i], "--context") == 0) && i + 1 < argc) {
            opts.context_lines = atoi(argv[++i]);
            if (opts.context_lines < 0) opts.context_lines = 0;
        } else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            opts.level = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            opts.threads = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--max") == 0 && i + 1 < argc) {
            opts.max_matches = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--lines") == 0 && i + 1 < argc) {
            parse_line_range(argv[++i], &opts.line_start, &opts.line_end);
        } else if (strcmp(argv[i], "--glob") == 0 && i + 1 < argc) {
            opts.glob_filter = argv[++i];
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out_dir = argv[++i];
        } else if (strncmp(argv[i], "-o", 2) == 0 && argv[i][2] != '\0') {
            out_dir = argv[i] + 2;
        } else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (_stricmp(m, "deflate") == 0) opts.zip_method = FARC_ZIP_DEFLATE;
            else if (_stricmp(m, "zstd") == 0) opts.zip_method = FARC_ZIP_ZSTD;
            else if (_stricmp(m, "store") == 0) opts.zip_method = FARC_ZIP_STORE;
            else {
                if (opts.json_mode || in_batch) emit_json_error("unknown zip method");
                else fprintf(stderr, "farc: unknown method '%s'\n", m);
                free(pos_args);
                return 1;
            }
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_help();
            free(pos_args);
            return 0;
        } else {
            pos_args[n_pos++] = argv[i];
        }
    }
    if (in_batch && !opts.json_mode) opts.json_mode = 1;
    farc_set_quiet_stderr(opts.json_mode != 0);

    int rc = 1;
    double t0 = farc_now_sec();

    if (cmd == CMD_ADD) {
        if (n_pos < 2) {
            if (opts.json_mode) emit_json_error("'a' requires <archive> and <input>");
            else fprintf(stderr, "farc: 'a' requires <archive> and at least one <input>\n");
            goto cleanup;
        }
        const char *archive = pos_args[0];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) {
            if (opts.json_mode) emit_json_error("unsupported archive extension (use .zip, .tar.zst, .tzst, .zst, .tar.gz, .tgz, .gz, .tar)");
            else fprintf(stderr, "farc: unsupported extension for '%s' (use .zip, .tar.zst, .tzst, .zst, .tar.gz, .tgz, .gz, .tar)\n", archive);
            goto cleanup;
        }

        if (fmt == FMT_ZST || fmt == FMT_GZ) {
            const char *fstr = (fmt == FMT_GZ) ? "gz" : "zst";
            if (n_pos != 2 || farc_is_directory(pos_args[1])) {
                if (opts.json_mode) emit_json_error(fmt == FMT_GZ ? ".gz requires a single file input" : ".zst requires a single file input");
                else fprintf(stderr, "farc: .%s compresses a single file; use .tar.%s for directories\n", fstr, fstr);
                goto cleanup;
            }
            uint64_t in_sz = 0, out_sz = 0;
            farc_get_file_size(pos_args[1], &in_sz);
            if (opts.dry_run) {
                rc = 0;
            } else {
                rc = (fmt == FMT_GZ)
                    ? farc_gz_compress_file(archive, pos_args[1], &opts)
                    : farc_zst_compress_file(archive, pos_args[1], &opts);
                if (rc == 0) farc_get_file_size(archive, &out_sz);
            }
            if (rc == 0) {
                double dt = farc_now_sec() - t0;
                double mbps = dt > 0 ? ((double)in_sz / (1024.0 * 1024.0)) / dt : 0.0;
                double ratio = in_sz ? (100.0 * (double)out_sz / (double)in_sz) : 100.0;
                if (opts.json_mode) {
                    fprintf(stdout, "{\"ok\":true,\"command\":\"a\",\"format\":\"%s\",\"archive\":", fstr);
                    farc_json_print_str(stdout, archive);
                    fprintf(stdout, ",\"dry_run\":%s,\"seekable\":%s,\"entries\":1,\"bytes_in\":%llu,"
                                    "\"bytes_out\":%llu,\"ratio_pct\":%.2f,\"elapsed_ms\":%.2f,\"throughput_mbps\":%.1f}\n",
                            opts.dry_run ? "true" : "false",
                            (fmt == FMT_ZST && opts.seekable) ? "true" : "false",
                            (unsigned long long)in_sz, (unsigned long long)out_sz,
                            ratio, dt * 1000.0, mbps);
                } else if (!opts.quiet) {
                    char b1[32], b2[32];
                    if (opts.dry_run) {
                        printf("[dry-run] Would create %s from %s (%s)\n",
                               archive, pos_args[1], farc_fmt_bytes(in_sz, b1, sizeof(b1)));
                    } else {
                        printf("Created %s: %s -> %s (%.1f%%) in %.3fs (%.1f MB/s)\n",
                               archive, farc_fmt_bytes(in_sz, b1, sizeof(b1)),
                               farc_fmt_bytes(out_sz, b2, sizeof(b2)), ratio, dt, mbps);
                    }
                }
            } else if (opts.json_mode) {
                emit_json_error(fmt == FMT_GZ ? "gzip compression failed" : "zst compression failed");
            }
        } else {
            farc_file_list fl;
            farc_file_list_init(&fl);
            if (farc_scan_inputs(pos_args + 1, n_pos - 1, &fl, opts.use_gitignore != 0) != 0) {
                if (opts.json_mode) emit_json_error("failed to scan input paths");
                farc_file_list_free(&fl);
                goto cleanup;
            }
            if (opts.dry_run) {
                rc = 0;
            } else if (fmt == FMT_ZIP) {
                rc = farc_zip_create(archive, &fl, &opts);
            } else if (fmt == FMT_TARGZ) {
                rc = farc_tar_create_ex(archive, &fl, &opts, FARC_TAR_GZIP);
            } else if (fmt == FMT_TAR) {
                rc = farc_tar_create_ex(archive, &fl, &opts, FARC_TAR_RAW);
            } else {
                rc = farc_tar_create_ex(archive, &fl, &opts, FARC_TAR_ZSTD);
            }
            if (rc == 0) {
                double dt = farc_now_sec() - t0;
                uint64_t out_sz = 0;
                if (!opts.dry_run) farc_get_file_size(archive, &out_sz);
                double mbps = dt > 0 ? ((double)fl.total_bytes / (1024.0 * 1024.0)) / dt : 0.0;
                double ratio = fl.total_bytes ? (100.0 * (double)out_sz / (double)fl.total_bytes) : 100.0;
                const char *fstr = (fmt == FMT_ZIP) ? "zip"
                                 : (fmt == FMT_TARGZ) ? "tar.gz"
                                 : (fmt == FMT_TAR) ? "tar" : "tar.zst";
                if (opts.json_mode) {
                    fputs("{\"ok\":true,\"command\":\"a\",\"format\":", stdout);
                    farc_json_print_str(stdout, fstr);
                    fputs(",\"archive\":", stdout);
                    farc_json_print_str(stdout, archive);
                    fprintf(stdout, ",\"dry_run\":%s,\"seekable\":%s,\"entries\":%zu,\"skipped_entries\":%zu,"
                                    "\"bytes_in\":%llu,\"bytes_out\":%llu,\"ratio_pct\":%.2f,"
                                    "\"elapsed_ms\":%.2f,\"throughput_mbps\":%.1f}\n",
                            opts.dry_run ? "true" : "false",
                            (fmt == FMT_TARZST && opts.seekable) ? "true" : "false",
                            fl.count, fl.skipped_count,
                            (unsigned long long)fl.total_bytes, (unsigned long long)out_sz,
                            ratio, dt * 1000.0, mbps);
                } else if (!opts.quiet) {
                    char b1[32], b2[32];
                    if (opts.dry_run) {
                        printf("[dry-run] Would pack %zu entries (skipped %zu, %s) -> %s\n",
                               fl.count, fl.skipped_count,
                               farc_fmt_bytes(fl.total_bytes, b1, sizeof(b1)), archive);
                    } else {
                        printf("Created %s (%zu entries%s): %s -> %s (%.1f%%) in %.3fs (%.1f MB/s)\n",
                               archive, fl.count,
                               fl.skipped_count ? ", gitignore filtered" : "",
                               farc_fmt_bytes(fl.total_bytes, b1, sizeof(b1)),
                               farc_fmt_bytes(out_sz, b2, sizeof(b2)), ratio, dt, mbps);
                    }
                }
            } else if (opts.json_mode) {
                emit_json_error("archive creation failed");
            }
            farc_file_list_free(&fl);
        }
    } else if (cmd == CMD_EXTRACT || cmd == CMD_TEST) {
        if (n_pos < 1) {
            if (opts.json_mode) emit_json_error("missing archive path");
            else fprintf(stderr, "farc: missing <archive>\n");
            goto cleanup;
        }
        if (n_pos > 1) {
            if (cmd == CMD_EXTRACT) {
                farc_set_error("unexpected extra argument '%s'; use '-o <dir>' for output directory or '--glob <pattern>' for selective extract", pos_args[1]);
                if (opts.json_mode) emit_json_error("unexpected extra argument");
                else fprintf(stderr, "farc: unexpected extra argument '%s' (use '-o <dir>' for output directory or '--glob <pattern>' for selective extract)\n", pos_args[1]);
            } else {
                farc_set_error("unexpected extra argument '%s'; 't' takes only <archive>", pos_args[1]);
                if (opts.json_mode) emit_json_error("unexpected extra argument");
                else fprintf(stderr, "farc: unexpected extra argument '%s' ('t' takes only <archive>)\n", pos_args[1]);
            }
            goto cleanup;
        }
        const char *archive = pos_args[0];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) fmt = detect_format_by_magic(archive);
        bool test_only = (cmd == CMD_TEST);

        farc_hash_list hlist;
        bool use_hashes = (!test_only && opts.emit_sha256 != 0);
        if (use_hashes) {
            farc_hash_list_init(&hlist);
            opts.hash_out = &hlist;
        }

        if (fmt == FMT_ZIP)         rc = farc_zip_extract(archive, out_dir, &opts, test_only);
        else if (fmt == FMT_TARZST) rc = farc_tar_extract_ex(archive, out_dir, &opts, test_only, FARC_TAR_ZSTD);
        else if (fmt == FMT_TARGZ)  rc = farc_tar_extract_ex(archive, out_dir, &opts, test_only, FARC_TAR_GZIP);
        else if (fmt == FMT_TAR)    rc = farc_tar_extract_ex(archive, out_dir, &opts, test_only, FARC_TAR_RAW);
        else if (fmt == FMT_ZST)    rc = farc_zst_decompress_file(archive, out_dir, &opts, test_only);
        else if (fmt == FMT_GZ)     rc = farc_gz_decompress_file(archive, out_dir, &opts, test_only);
        else {
            if (use_hashes) farc_hash_list_free(&hlist);
            if (opts.json_mode) emit_json_error("unrecognized archive format");
            else fprintf(stderr, "farc: unrecognized archive format '%s'\n", archive);
            goto cleanup;
        }

        double dt = farc_now_sec() - t0;
        if (rc == 0) {
            if (opts.json_mode) {
                fputs("{\"ok\":true,\"command\":", stdout);
                farc_json_print_str(stdout, test_only ? "t" : "x");
                fputs(",\"archive\":", stdout);
                farc_json_print_str(stdout, archive);
                if (!test_only) {
                    fputs(",\"out_dir\":", stdout);
                    farc_json_print_str(stdout, out_dir);
                }
                if (use_hashes) {
                    fputs(",\"files\":[", stdout);
                    for (size_t hi = 0; hi < hlist.count; hi++) {
                        if (hi > 0) fputc(',', stdout);
                        fputs("{\"name\":", stdout);
                        farc_json_print_str(stdout, hlist.items[hi].name);
                        fputs(",\"path\":", stdout);
                        farc_json_print_str(stdout, hlist.items[hi].path);
                        fprintf(stdout, ",\"size\":%llu,\"sha256\":\"%s\"}",
                                (unsigned long long)hlist.items[hi].size, hlist.items[hi].sha256);
                    }
                    fputc(']', stdout);
                }
                fprintf(stdout, ",\"elapsed_ms\":%.2f}\n", dt * 1000.0);
            } else if (!opts.quiet) {
                if (use_hashes) {
                    for (size_t hi = 0; hi < hlist.count; hi++) {
                        printf("%s  %s\n", hlist.items[hi].sha256, hlist.items[hi].path);
                    }
                }
                printf("%s %s OK in %.3fs\n", test_only ? "Tested" : "Extracted", archive, dt);
            }
        } else if (opts.json_mode) {
            emit_json_error(test_only ? "integrity check failed" : "extraction failed");
        }
        if (use_hashes) farc_hash_list_free(&hlist);
    } else if (cmd == CMD_LIST) {
        if (n_pos < 1) {
            if (opts.json_mode) emit_json_error("'l' requires <archive>");
            else fprintf(stderr, "farc: 'l' requires <archive>\n");
            goto cleanup;
        }
        if (n_pos > 1) {
            farc_set_error("unexpected extra argument '%s'; use '--glob <pattern>' to filter entries", pos_args[1]);
            if (opts.json_mode) emit_json_error("unexpected extra argument");
            else fprintf(stderr, "farc: unexpected extra argument '%s' (use '--glob <pattern>' to filter entries)\n", pos_args[1]);
            goto cleanup;
        }
        const char *archive = pos_args[0];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) fmt = detect_format_by_magic(archive);
        if (fmt == FMT_ZIP)         rc = farc_zip_list(archive, &opts);
        else if (fmt == FMT_TARZST) rc = farc_tar_list_ex(archive, &opts, FARC_TAR_ZSTD);
        else if (fmt == FMT_TARGZ)  rc = farc_tar_list_ex(archive, &opts, FARC_TAR_GZIP);
        else if (fmt == FMT_TAR)    rc = farc_tar_list_ex(archive, &opts, FARC_TAR_RAW);
        else {
            if (opts.json_mode) emit_json_error("listing not supported for this format");
            else fprintf(stderr, "farc: listing not supported for '%s'\n", archive);
        }
    } else if (cmd == CMD_CAT) {
        if (n_pos < 1) {
            if (opts.json_mode) emit_json_error("'cat' requires <archive> [<entry>]");
            else fprintf(stderr, "farc: 'cat' requires <archive> [<entry>]\n");
            goto cleanup;
        }
        if (n_pos > 2) {
            farc_set_error("unexpected extra argument '%s'", pos_args[2]);
            if (opts.json_mode) emit_json_error("unexpected extra argument");
            else fprintf(stderr, "farc: unexpected extra argument '%s'\n", pos_args[2]);
            goto cleanup;
        }
        const char *archive = pos_args[0];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) fmt = detect_format_by_magic(archive);
        if (fmt == FMT_ZST) {
            rc = farc_zst_cat_file(archive, &opts);
        } else if (fmt == FMT_GZ) {
            rc = farc_gz_cat_file(archive, &opts);
        } else {
            if (n_pos < 2) {
                if (opts.json_mode) emit_json_error("'cat' requires <entry> for multi-file archive");
                else fprintf(stderr, "farc: 'cat' requires <entry> path for multi-file archive\n");
                goto cleanup;
            }
            if (fmt == FMT_ZIP)         rc = farc_zip_cat(archive, pos_args[1], &opts);
            else if (fmt == FMT_TARZST) rc = farc_tar_cat_ex(archive, pos_args[1], &opts, FARC_TAR_ZSTD);
            else if (fmt == FMT_TARGZ)  rc = farc_tar_cat_ex(archive, pos_args[1], &opts, FARC_TAR_GZIP);
            else if (fmt == FMT_TAR)    rc = farc_tar_cat_ex(archive, pos_args[1], &opts, FARC_TAR_RAW);
            else if (opts.json_mode)    emit_json_error("unsupported archive format for cat");
            else fprintf(stderr, "farc: unsupported archive format '%s'\n", archive);
        }
    } else if (cmd == CMD_GREP) {
        if (n_pos < 2) {
            if (opts.json_mode) emit_json_error("'grep' requires <archive> <pattern>");
            else fprintf(stderr, "farc: 'grep' requires <archive> <pattern>\n");
            goto cleanup;
        }
        if (n_pos > 2) {
            farc_set_error("unexpected extra argument '%s'; use '--glob <pattern>' to filter files", pos_args[2]);
            if (opts.json_mode) emit_json_error("unexpected extra argument");
            else fprintf(stderr, "farc: unexpected extra argument '%s' (use '--glob <pattern>' to filter files)\n", pos_args[2]);
            goto cleanup;
        }
        const char *archive = pos_args[0];
        const char *pattern = pos_args[1];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) fmt = detect_format_by_magic(archive);
        if (fmt == FMT_ZIP)         rc = farc_zip_grep(archive, pattern, &opts);
        else if (fmt == FMT_TARZST) rc = farc_tar_grep_ex(archive, pattern, &opts, FARC_TAR_ZSTD);
        else if (fmt == FMT_TARGZ)  rc = farc_tar_grep_ex(archive, pattern, &opts, FARC_TAR_GZIP);
        else if (fmt == FMT_TAR)    rc = farc_tar_grep_ex(archive, pattern, &opts, FARC_TAR_RAW);
        else if (fmt == FMT_ZST)    rc = farc_zst_grep_file(archive, pattern, &opts);
        else if (fmt == FMT_GZ)     rc = farc_gz_grep_file(archive, pattern, &opts);
        else {
            if (opts.json_mode) emit_json_error("unsupported archive format for grep");
            else fprintf(stderr, "farc: unrecognized archive format '%s'\n", archive);
        }
    }

cleanup:
    free(pos_args);
    return rc == 0 ? 0 : 1;
}

/* Parse a JSON string array line: ["cmd", "arg1", ...] -> malloc'd argv (caller frees) */
static int parse_json_str_array(const char *line, char ***out_argv, int *out_argc) {
    *out_argv = NULL;
    *out_argc = 0;
    const char *p = line;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '[') return -1;
    p++;

    int cap = 16, n = 1;
    char **arr = (char **)calloc((size_t)cap, sizeof(char *));
    if (!arr) return -1;
    arr[0] = farc_strdup("farc");
    if (!arr[0]) { free(arr); return -1; }

    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == ']') { p++; break; }
        if (n > 1) {
            if (*p != ',') goto fail;
            p++;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        }
        if (*p != '"') goto fail;
        p++;

        size_t scap = 64, slen = 0;
        char *s = (char *)malloc(scap);
        if (!s) goto fail;
        while (*p && *p != '"') {
            unsigned char ch = (unsigned char)*p++;
            if (ch == '\\') {
                if (!*p) { free(s); goto fail; }
                char esc = *p++;
                switch (esc) {
                    case '"':  ch = '"';  break;
                    case '\\': ch = '\\'; break;
                    case '/':  ch = '/';  break;
                    case 'b':  ch = '\b'; break;
                    case 'f':  ch = '\f'; break;
                    case 'n':  ch = '\n'; break;
                    case 'r':  ch = '\r'; break;
                    case 't':  ch = '\t'; break;
                    case 'u': {
                        unsigned code = 0;
                        for (int k = 0; k < 4; k++) {
                            char h = p[k];
                            if (h >= '0' && h <= '9') code = (code << 4) | (unsigned)(h - '0');
                            else if (h >= 'a' && h <= 'f') code = (code << 4) | (unsigned)(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') code = (code << 4) | (unsigned)(h - 'A' + 10);
                            else { free(s); goto fail; }
                        }
                        p += 4;
                        if (slen + 4 >= scap) {
                            scap *= 2;
                            char *ns = (char *)realloc(s, scap);
                            if (!ns) { free(s); goto fail; }
                            s = ns;
                        }
                        if (code < 0x80) {
                            s[slen++] = (char)code;
                        } else if (code < 0x800) {
                            s[slen++] = (char)(0xC0 | (code >> 6));
                            s[slen++] = (char)(0x80 | (code & 0x3F));
                        } else {
                            s[slen++] = (char)(0xE0 | (code >> 12));
                            s[slen++] = (char)(0x80 | ((code >> 6) & 0x3F));
                            s[slen++] = (char)(0x80 | (code & 0x3F));
                        }
                        continue;
                    }
                    default: free(s); goto fail;
                }
            }
            if (slen + 2 >= scap) {
                scap *= 2;
                char *ns = (char *)realloc(s, scap);
                if (!ns) { free(s); goto fail; }
                s = ns;
            }
            s[slen++] = (char)ch;
        }
        if (*p != '"') { free(s); goto fail; }
        p++;
        s[slen] = '\0';

        if (n >= cap) {
            cap *= 2;
            char **na = (char **)realloc(arr, (size_t)cap * sizeof(char *));
            if (!na) { free(s); goto fail; }
            arr = na;
        }
        arr[n++] = s;
    }

    *out_argv = arr;
    *out_argc = n;
    return 0;

fail:
    for (int i = 0; i < n; i++) free(arr[i]);
    free(arr);
    return -1;
}

static int run_batch_mode(void) {
    size_t cap = 4096;
    char *line = (char *)malloc(cap);
    if (!line) return 1;

    for (;;) {
        size_t len = 0;
        int c;
        while ((c = fgetc(stdin)) != EOF) {
            if (c == '\n') break;
            if (len + 2 >= cap) {
                cap *= 2;
                char *nl = (char *)realloc(line, cap);
                if (!nl) { free(line); return 1; }
                line = nl;
            }
            line[len++] = (char)c;
        }
        if (len == 0 && c == EOF) break;
        line[len] = '\0';

        const char *p = line;
        /* Skip optional UTF-8 BOM on first line */
        if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (*p == '\0' || *p == '#') {
            if (c == EOF) break;
            continue;
        }

        char **bargv = NULL;
        int bargc = 0;
        if (parse_json_str_array(p, &bargv, &bargc) != 0 || bargc < 2) {
            farc_clear_error();
            farc_emit_json_error("batch expects JSON string array per line, e.g. [\"l\",\"--json\",\"archive.zip\"]");
            fflush(stdout);
            if (bargv) {
                for (int i = 0; i < bargc; i++) free(bargv[i]);
                free(bargv);
            }
        } else {
            farc_dispatch(bargc, bargv, true);
            fflush(stdout);
            for (int i = 0; i < bargc; i++) free(bargv[i]);
            free(bargv);
        }
        if (c == EOF) break;
    }

    free(line);
    return 0;
}

int main(void) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    int argc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wargv || argc < 2) {
        if (wargv) LocalFree(wargv);
        print_help();
        return 1;
    }

    char **argv = (char **)calloc((size_t)argc, sizeof(char *));
    for (int i = 0; i < argc; i++) argv[i] = farc_wide_to_utf8(wargv[i]);
    LocalFree(wargv);

    int rc = 0;
    if (strcmp(argv[1], "batch") == 0) {
        rc = run_batch_mode();
    } else {
        rc = farc_dispatch(argc, argv, false);
    }

    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return rc;
}
