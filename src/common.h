#ifndef FARC_COMMON_H
#define FARC_COMMON_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FARC_VERSION "1.2.0"

#define FARC_ZIP_STORE   0
#define FARC_ZIP_DEFLATE 8
#define FARC_ZIP_ZSTD    93

#define FARC_MIN(a, b) ((a) < (b) ? (a) : (b))
#define FARC_MAX(a, b) ((a) > (b) ? (a) : (b))

typedef struct {
    char *name;
    char *path;
    uint64_t size;
    char sha256[65];
} farc_hash_item;

typedef struct {
    farc_hash_item *items;
    size_t count;
    size_t cap;
    CRITICAL_SECTION cs;
    bool cs_init;
} farc_hash_list;

typedef struct {
    int level;           /* -1 = format default (6 for ZIP/Deflate, 3 for Zstd) */
    int threads;         /* 0 = auto CPU count */
    int zip_method;      /* FARC_ZIP_DEFLATE, FARC_ZIP_ZSTD, FARC_ZIP_STORE */
    int quiet;
    int json_mode;       /* --json: machine-readable structured output */
    int dry_run;         /* --dry-run: scan & report without writing archive */
    int use_gitignore;   /* --gitignore / --code: skip .git, node_modules & .gitignore rules */
    int seekable;        /* --seekable: official Zstd Seekable Format (parallel decode + random access) */
    int ignore_case;     /* -i: case-insensitive grep */
    int context_lines;   /* -C N: context lines before/after each grep match */
    int emit_sha256;     /* --sha256: compute SHA-256 on extracted/listed files */
    size_t max_matches;  /* --max N: limit matches (grep) or entries (list), 0 = unlimited */
    uint64_t line_start; /* --lines A:B (1-based inclusive, 0 = start) */
    uint64_t line_end;   /* --lines A:B (1-based inclusive, 0 = end) */
    const char *glob_filter; /* --glob <pat>: filter entries in l, grep, x */
    farc_hash_list *hash_out; /* optional collector populated when emit_sha256 != 0 */
} farc_opts;

typedef struct {
    char *disk_path;     /* UTF-8 source path on disk */
    char *arc_path;      /* UTF-8 normalized relative path inside archive ('/') */
    uint64_t size;       /* file size in bytes (0 for dirs) */
    uint64_t mtime_unix; /* Unix epoch seconds */
    uint32_t dos_time;   /* (dos_date << 16) | dos_time */
    uint32_t win_attrs;  /* Win32 file attributes */
    bool is_dir;
} farc_file_entry;

typedef struct {
    farc_file_entry *items;
    size_t count;
    size_t cap;
    uint64_t total_bytes;
    size_t skipped_count;
} farc_file_list;

/* Fast buffered Win32 file writer */
typedef struct {
    HANDLE handle;
    uint8_t *buf;
    size_t cap;
    size_t used;
    uint64_t file_pos; /* logical offset in output file */
    bool error;
} farc_buf_writer;

/* Open-addressing hash set for caching created directories */
typedef struct {
    char **keys;
    size_t cap;
    size_t count;
} farc_dir_cache;

/* High-resolution monotonic clock in seconds */
double farc_now_sec(void);
int farc_get_cpu_count(void);

/* UTF-8 <-> UTF-16 helpers (caller must free returned pointer) */
wchar_t *farc_utf8_to_wide(const char *s);
wchar_t *farc_utf8_to_wide_path(const char *s); /* adds \\?\ if needed */
char *farc_wide_to_utf8(const wchar_t *w);
char *farc_oem_to_utf8(const char *s, size_t len);
char *farc_strdup(const char *s);
char *farc_strndup(const char *s, size_t n);

/* Timestamps */
uint64_t farc_filetime_to_unix(FILETIME ft);
FILETIME farc_unix_to_filetime(uint64_t t);
uint32_t farc_filetime_to_dos(FILETIME ft);
FILETIME farc_dos_to_filetime(uint32_t dos_dt);

/* File list scanning (with optional .gitignore + code-garbage filtering) */
void farc_file_list_init(farc_file_list *fl);
void farc_file_list_free(farc_file_list *fl);
int farc_scan_inputs(const char *const *inputs, int n_inputs,
                     farc_file_list *out, bool use_gitignore);

/* Safe archive path handling */
bool farc_sanitize_arc_path(const char *in, char *out, size_t out_cap);
char *farc_join_path(const char *base, const char *rel);
bool farc_arc_path_match(const char *entry_name, const char *query);

/* Directory creation with cache & safe reparse-point-free extraction */
void farc_dir_cache_init(farc_dir_cache *c);
void farc_dir_cache_free(farc_dir_cache *c);
bool farc_dir_cache_has(const farc_dir_cache *c, const char *key);
void farc_dir_cache_add(farc_dir_cache *c, const char *key);
int farc_mkdir_p_cached(const char *dir_utf8, farc_dir_cache *cache);
int farc_ensure_parent_dirs(const char *file_path_utf8, farc_dir_cache *cache);
int farc_ensure_safe_extract_path(const char *out_root, const char *safe_rel,
                                  bool is_dir, farc_dir_cache *cache);

/* Atomic load helper (avoids C11/TSan data races on volatile LONG flags) */
static inline LONG farc_atomic_load_long(volatile LONG *p) {
    return InterlockedCompareExchange(p, 0, 0);
}

/* Buffered Win32 writer */
int farc_bw_init(farc_buf_writer *bw, HANDLE h, size_t buf_size);
int farc_bw_write(farc_buf_writer *bw, const void *data, size_t len);
int farc_bw_flush(farc_buf_writer *bw);
int farc_bw_pwrite(farc_buf_writer *bw, uint64_t offset, const void *data, size_t len);
void farc_bw_free(farc_buf_writer *bw);

/* Low-level Win32 I/O helpers (handle >4GB safely) */
bool farc_write_all(HANDLE h, const void *buf, size_t len);
bool farc_read_all(HANDLE h, void *buf, size_t len, size_t *out_read);
void farc_set_file_mtime_ft(HANDLE h, FILETIME ft);
bool farc_get_file_size(const char *path_utf8, uint64_t *out_size);
bool farc_is_directory(const char *path_utf8);

/* AI-Agent helpers: JSON escaping, binary detection, line slicing, fast search */
void farc_json_print_str(FILE *f, const char *s);
void farc_json_print_str_n(FILE *f, const char *s, size_t n);
bool farc_is_binary_buf(const uint8_t *buf, size_t len);
void farc_emit_cat_output(const char *entry_name, const uint8_t *buf, size_t len,
                          const farc_opts *opts);
const uint8_t *farc_memmem_ci(const uint8_t *hay, size_t hlen,
                              const uint8_t *needle, size_t nlen, bool ignore_case);
bool farc_glob_match(const char *pat, const char *str);
bool farc_entry_matches_glob(const char *entry_name, const char *glob_pat);

/* Thread-safe first-error diagnostic capture (surfaced inside --json errors) */
void farc_clear_error(void);
void farc_set_error(const char *fmt, ...);
void farc_set_quiet_stderr(bool quiet);
void farc_err(const char *fmt, ...);
const char *farc_get_error(void);
void farc_emit_json_error(const char *fallback);

/* Thread-safe SHA-256 result collector (--sha256) */
void farc_hash_list_init(farc_hash_list *hl);
void farc_hash_list_add(farc_hash_list *hl, const char *name, const char *path,
                        uint64_t size, const char sha256[65]);
void farc_hash_list_free(farc_hash_list *hl);

/* Print context lines before/after a match inside an in-memory buffer */
void farc_emit_grep_context_json(FILE *f, const uint8_t *buf, size_t len,
                                 size_t line_start_off, size_t line_end_off, int ctx_n);
void farc_emit_grep_context_text(FILE *f, const char *file_prefix, const uint8_t *buf, size_t len,
                                 size_t line_start_off, size_t line_end_off,
                                 uint64_t line_no, int ctx_n, bool after_mode);

/* Little-endian helpers */
static inline uint16_t farc_rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t farc_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t farc_rd64(const uint8_t *p) {
    return (uint64_t)farc_rd32(p) | ((uint64_t)farc_rd32(p + 4) << 32);
}
static inline void farc_wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}
static inline void farc_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}
static inline void farc_wr64(uint8_t *p, uint64_t v) {
    farc_wr32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    farc_wr32(p + 4, (uint32_t)(v >> 32));
}

/* Combine CRC-32 of two sequential blocks in O(log len2) */
uint32_t farc_crc32_combine(uint32_t crc1, uint32_t crc2, uint64_t len2);

/* Pretty byte formatting into caller buffer */
const char *farc_fmt_bytes(uint64_t bytes, char *buf, size_t cap);

#endif /* FARC_COMMON_H */
