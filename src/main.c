#include "common.h"
#include "zip_engine.h"
#include "tarzst_engine.h"
#include <shellapi.h>
#include <ctype.h>

typedef enum {
    FMT_UNKNOWN = 0,
    FMT_ZIP,
    FMT_TARZST,
    FMT_ZST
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
    return FMT_UNKNOWN;
}

static farc_format detect_format_by_magic(const char *path) {
    wchar_t *w = farc_utf8_to_wide_path(path);
    if (!w) return FMT_UNKNOWN;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return FMT_UNKNOWN;
    uint8_t magic[4] = {0};
    DWORD got = 0;
    ReadFile(h, magic, 4, &got, NULL);
    CloseHandle(h);
    if (got >= 4) {
        if (magic[0] == 'P' && magic[1] == 'K') return FMT_ZIP;
        if (magic[0] == 0x28 && magic[1] == 0xB5 && magic[2] == 0x2F && magic[3] == 0xFD) {
            return ends_with_ci(path, ".tar.zst") || ends_with_ci(path, ".tzst")
                ? FMT_TARZST : FMT_ZST;
        }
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
        "  farc grep [options] <archive> <pattern>            Zero-unpack parallel search inside archive\n\n"
        "Formats:\n"
        "  .zip                Standard ZIP (parallel AVX2 libdeflate + parallel chunks, ZIP64, UTF-8)\n"
        "  .tar.zst / .tzst    Streaming TAR + full Zstd (levels 1..19, solid sort, optional --seekable)\n"
        "  .zst                Single-file Zstandard (monolithic MT or --seekable parallel decode)\n\n"
        "Options:\n"
        "  -l <N>              Compression level (ZIP: 0..12 [def 6], ZST: 1..19 [def 3])\n"
        "  -m <method>         ZIP method: deflate (default), zstd (method 93), store\n"
        "  -t <N>              Worker threads (default: %d logical cores)\n"
        "  -o <dir>            Output directory for extract (default: current dir)\n"
        "  --seekable          Write official Zstd Seekable Format (parallel decode + random access)\n"
        "  --gitignore, --code Skip .git, node_modules, .venv, target & .gitignore rules\n"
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
    fputs("{\"ok\":false,\"error\":", stdout);
    farc_json_print_str(stdout, msg);
    fputs("}\n", stdout);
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

    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        print_help();
        for (int i = 0; i < argc; i++) free(argv[i]);
        free(argv);
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0) {
        printf("farc %s\n", FARC_VERSION);
        for (int i = 0; i < argc; i++) free(argv[i]);
        free(argv);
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
        fprintf(stderr, "farc: unknown command '%s' (use a, x, l, t, cat, grep)\n", argv[1]);
        for (int i = 0; i < argc; i++) free(argv[i]);
        free(argv);
        return 1;
    }

    farc_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.level = -1;
    opts.zip_method = FARC_ZIP_DEFLATE;

    const char *out_dir = ".";
    const char **pos_args = (const char **)malloc((size_t)argc * sizeof(char *));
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
        } else if (strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "--ignore-case") == 0) {
            opts.ignore_case = 1;
        } else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            opts.level = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            opts.threads = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--max") == 0 && i + 1 < argc) {
            opts.max_matches = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--lines") == 0 && i + 1 < argc) {
            parse_line_range(argv[++i], &opts.line_start, &opts.line_end);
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
                if (opts.json_mode) emit_json_error("unknown zip method");
                else fprintf(stderr, "farc: unknown method '%s'\n", m);
                free(pos_args);
                for (int k = 0; k < argc; k++) free(argv[k]);
                free(argv);
                return 1;
            }
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_help();
            free(pos_args);
            for (int k = 0; k < argc; k++) free(argv[k]);
            free(argv);
            return 0;
        } else {
            pos_args[n_pos++] = argv[i];
        }
    }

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
            if (opts.json_mode) emit_json_error("unsupported archive extension");
            else fprintf(stderr, "farc: unsupported extension for '%s' (use .zip, .tar.zst, .tzst, .zst)\n", archive);
            goto cleanup;
        }

        if (fmt == FMT_ZST) {
            if (n_pos != 2 || farc_is_directory(pos_args[1])) {
                if (opts.json_mode) emit_json_error(".zst requires a single file input");
                else fprintf(stderr, "farc: .zst compresses a single file; use .tar.zst for directories\n");
                goto cleanup;
            }
            uint64_t in_sz = 0, out_sz = 0;
            farc_get_file_size(pos_args[1], &in_sz);
            if (opts.dry_run) {
                rc = 0;
            } else {
                rc = farc_zst_compress_file(archive, pos_args[1], &opts);
                if (rc == 0) farc_get_file_size(archive, &out_sz);
            }
            if (rc == 0) {
                double dt = farc_now_sec() - t0;
                double mbps = dt > 0 ? ((double)in_sz / (1024.0 * 1024.0)) / dt : 0.0;
                double ratio = in_sz ? (100.0 * (double)out_sz / (double)in_sz) : 100.0;
                if (opts.json_mode) {
                    fputs("{\"ok\":true,\"command\":\"a\",\"format\":\"zst\",\"archive\":", stdout);
                    farc_json_print_str(stdout, archive);
                    fprintf(stdout, ",\"dry_run\":%s,\"seekable\":%s,\"entries\":1,\"bytes_in\":%llu,"
                                    "\"bytes_out\":%llu,\"ratio_pct\":%.2f,\"elapsed_ms\":%.2f,\"throughput_mbps\":%.1f}\n",
                            opts.dry_run ? "true" : "false", opts.seekable ? "true" : "false",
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
                emit_json_error("zst compression failed");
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
            } else {
                rc = (fmt == FMT_ZIP)
                    ? farc_zip_create(archive, &fl, &opts)
                    : farc_tarzst_create(archive, &fl, &opts);
            }
            if (rc == 0) {
                double dt = farc_now_sec() - t0;
                uint64_t out_sz = 0;
                if (!opts.dry_run) farc_get_file_size(archive, &out_sz);
                double mbps = dt > 0 ? ((double)fl.total_bytes / (1024.0 * 1024.0)) / dt : 0.0;
                double ratio = fl.total_bytes ? (100.0 * (double)out_sz / (double)fl.total_bytes) : 100.0;
                if (opts.json_mode) {
                    fputs("{\"ok\":true,\"command\":\"a\",\"format\":", stdout);
                    farc_json_print_str(stdout, fmt == FMT_ZIP ? "zip" : "tar.zst");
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
        const char *archive = pos_args[0];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) fmt = detect_format_by_magic(archive);
        bool test_only = (cmd == CMD_TEST);

        if (fmt == FMT_ZIP)         rc = farc_zip_extract(archive, out_dir, &opts, test_only);
        else if (fmt == FMT_TARZST) rc = farc_tarzst_extract(archive, out_dir, &opts, test_only);
        else if (fmt == FMT_ZST)    rc = farc_zst_decompress_file(archive, out_dir, &opts, test_only);
        else {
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
                fprintf(stdout, ",\"elapsed_ms\":%.2f}\n", dt * 1000.0);
            } else if (!opts.quiet) {
                printf("%s %s OK in %.3fs\n", test_only ? "Tested" : "Extracted", archive, dt);
            }
        } else if (opts.json_mode) {
            emit_json_error(test_only ? "integrity check failed" : "extraction failed");
        }
    } else if (cmd == CMD_LIST) {
        if (n_pos < 1) {
            if (opts.json_mode) emit_json_error("'l' requires <archive>");
            else fprintf(stderr, "farc: 'l' requires <archive>\n");
            goto cleanup;
        }
        const char *archive = pos_args[0];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) fmt = detect_format_by_magic(archive);
        if (fmt == FMT_ZIP)         rc = farc_zip_list(archive, &opts);
        else if (fmt == FMT_TARZST) rc = farc_tarzst_list(archive, &opts);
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
        const char *archive = pos_args[0];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) fmt = detect_format_by_magic(archive);
        if (fmt == FMT_ZST) {
            rc = farc_zst_cat_file(archive, &opts);
        } else {
            if (n_pos < 2) {
                if (opts.json_mode) emit_json_error("'cat' requires <entry> for multi-file archive");
                else fprintf(stderr, "farc: 'cat' requires <entry> path for multi-file archive\n");
                goto cleanup;
            }
            if (fmt == FMT_ZIP)         rc = farc_zip_cat(archive, pos_args[1], &opts);
            else if (fmt == FMT_TARZST) rc = farc_tarzst_cat(archive, pos_args[1], &opts);
            else if (opts.json_mode)    emit_json_error("unsupported archive format for cat");
        }
    } else if (cmd == CMD_GREP) {
        if (n_pos < 2) {
            if (opts.json_mode) emit_json_error("'grep' requires <archive> <pattern>");
            else fprintf(stderr, "farc: 'grep' requires <archive> <pattern>\n");
            goto cleanup;
        }
        const char *archive = pos_args[0];
        const char *pattern = pos_args[1];
        farc_format fmt = detect_format_by_name(archive);
        if (fmt == FMT_UNKNOWN) fmt = detect_format_by_magic(archive);
        if (fmt == FMT_ZIP)         rc = farc_zip_grep(archive, pattern, &opts);
        else if (fmt == FMT_TARZST) rc = farc_tarzst_grep(archive, pattern, &opts);
        else if (fmt == FMT_ZST)    rc = farc_zst_grep_file(archive, pattern, &opts);
        else {
            if (opts.json_mode) emit_json_error("unsupported archive format for grep");
            else fprintf(stderr, "farc: unrecognized archive format '%s'\n", archive);
        }
    }

cleanup:
    free(pos_args);
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return rc == 0 ? 0 : 1;
}
