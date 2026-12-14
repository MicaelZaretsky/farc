#include "common.h"
#include <ctype.h>
#include <stdarg.h>

/* ---------------- Thread-Safe Diagnostic Capture ---------------- */

static volatile LONG g_last_err_set = 0;
static volatile LONG g_quiet_stderr = 0;
static char g_last_err_buf[512] = {0};

void farc_clear_error(void) {
    g_last_err_buf[0] = '\0';
    InterlockedExchange(&g_last_err_set, 0);
}

void farc_set_quiet_stderr(bool quiet) {
    InterlockedExchange(&g_quiet_stderr, quiet ? 1 : 0);
}

void farc_set_error(const char *fmt, ...) {
    if (!fmt) return;
    if (InterlockedCompareExchange(&g_last_err_set, 1, 0) != 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_last_err_buf, sizeof(g_last_err_buf), fmt, ap);
    va_end(ap);
    g_last_err_buf[sizeof(g_last_err_buf) - 1] = '\0';
}

void farc_err(const char *fmt, ...) {
    if (!fmt) return;
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    tmp[sizeof(tmp) - 1] = '\0';

    const char *msg = tmp;
    if (strncmp(msg, "farc: ", 6) == 0) msg += 6;
    size_t len = strlen(msg);
    while (len > 0 && (msg[len - 1] == '\n' || msg[len - 1] == '\r')) len--;
    if (InterlockedCompareExchange(&g_last_err_set, 1, 0) == 0) {
        size_t cp = len < sizeof(g_last_err_buf) - 1 ? len : sizeof(g_last_err_buf) - 1;
        memcpy(g_last_err_buf, msg, cp);
        g_last_err_buf[cp] = '\0';
    }
    if (!farc_atomic_load_long(&g_quiet_stderr)) {
        fputs(tmp, stderr);
    }
}

const char *farc_get_error(void) {
    return farc_atomic_load_long(&g_last_err_set) ? g_last_err_buf : "";
}

void farc_emit_json_error(const char *fallback) {
    const char *msg = farc_get_error();
    if (!msg || !msg[0]) msg = fallback ? fallback : "operation failed";
    fputs("{\"ok\":false,\"error\":", stdout);
    farc_json_print_str(stdout, msg);
    fputs("}\n", stdout);
}

void farc_hash_list_init(farc_hash_list *hl) {
    memset(hl, 0, sizeof(*hl));
    InitializeCriticalSection(&hl->cs);
    hl->cs_init = true;
}

void farc_hash_list_add(farc_hash_list *hl, const char *name, const char *path,
                        uint64_t size, const char sha256[65]) {
    if (!hl || !hl->cs_init) return;
    EnterCriticalSection(&hl->cs);
    if (hl->count == hl->cap) {
        size_t ncap = hl->cap ? hl->cap * 2 : 32;
        farc_hash_item *ni = (farc_hash_item *)realloc(hl->items, ncap * sizeof(*ni));
        if (!ni) { LeaveCriticalSection(&hl->cs); return; }
        hl->items = ni;
        hl->cap = ncap;
    }
    farc_hash_item *it = &hl->items[hl->count++];
    it->name = farc_strdup(name ? name : "");
    it->path = farc_strdup(path ? path : "");
    it->size = size;
    memcpy(it->sha256, sha256, 65);
    LeaveCriticalSection(&hl->cs);
}

void farc_hash_list_free(farc_hash_list *hl) {
    if (!hl) return;
    for (size_t i = 0; i < hl->count; i++) {
        free(hl->items[i].name);
        free(hl->items[i].path);
    }
    free(hl->items);
    if (hl->cs_init) DeleteCriticalSection(&hl->cs);
    memset(hl, 0, sizeof(*hl));
}

void farc_emit_grep_context_json(FILE *f, const uint8_t *buf, size_t len,
                                 size_t line_start_off, size_t line_end_off, int ctx_n) {
    if (ctx_n <= 0) return;
    if (ctx_n > 32) ctx_n = 32;
    size_t b_starts[32], b_lens[32];
    int nb = 0;
    size_t p = line_start_off;
    while (nb < ctx_n && p > 0) {
        size_t end = p - 1; /* points at '\n' ending previous line */
        size_t s = end;
        while (s > 0 && buf[s - 1] != '\n') s--;
        size_t l = end - s;
        if (l > 0 && buf[s + l - 1] == '\r') l--;
        b_starts[nb] = s;
        b_lens[nb] = FARC_MIN(l, (size_t)400);
        nb++;
        p = s;
    }
    fputs(",\"before\":[", f);
    for (int i = nb - 1; i >= 0; i--) {
        if (i < nb - 1) fputc(',', f);
        farc_json_print_str_n(f, (const char *)(buf + b_starts[i]), b_lens[i]);
    }
    fputs("],\"after\":[", f);
    size_t a_pos = (line_end_off < len && buf[line_end_off] == '\n') ? (line_end_off + 1) : len;
    int na = 0;
    while (na < ctx_n && a_pos < len) {
        const uint8_t *nl = (const uint8_t *)memchr(buf + a_pos, '\n', len - a_pos);
        size_t a_end = nl ? (size_t)(nl - buf) : len;
        size_t l = a_end - a_pos;
        if (l > 0 && buf[a_pos + l - 1] == '\r') l--;
        if (na > 0) fputc(',', f);
        farc_json_print_str_n(f, (const char *)(buf + a_pos), FARC_MIN(l, (size_t)400));
        na++;
        a_pos = nl ? (a_end + 1) : len;
    }
    fputc(']', f);
}

void farc_emit_grep_context_text(FILE *f, const char *file_prefix, const uint8_t *buf, size_t len,
                                 size_t line_start_off, size_t line_end_off,
                                 uint64_t line_no, int ctx_n, bool after_mode) {
    if (ctx_n <= 0) return;
    if (ctx_n > 32) ctx_n = 32;
    if (!after_mode) {
        size_t b_starts[32], b_lens[32];
        int nb = 0;
        size_t p = line_start_off;
        while (nb < ctx_n && p > 0) {
            size_t end = p - 1;
            size_t s = end;
            while (s > 0 && buf[s - 1] != '\n') s--;
            size_t l = end - s;
            if (l > 0 && buf[s + l - 1] == '\r') l--;
            b_starts[nb] = s;
            b_lens[nb] = FARC_MIN(l, (size_t)400);
            nb++;
            p = s;
        }
        for (int i = nb - 1; i >= 0; i--) {
            uint64_t ln = line_no - (uint64_t)(i + 1);
            if (file_prefix) fprintf(f, "%s-%llu-", file_prefix, (unsigned long long)ln);
            else fprintf(f, "%llu-", (unsigned long long)ln);
            fwrite(buf + b_starts[i], 1, b_lens[i], f);
            fputc('\n', f);
        }
    } else {
        size_t a_pos = (line_end_off < len && buf[line_end_off] == '\n') ? (line_end_off + 1) : len;
        int na = 0;
        while (na < ctx_n && a_pos < len) {
            const uint8_t *nl = (const uint8_t *)memchr(buf + a_pos, '\n', len - a_pos);
            size_t a_end = nl ? (size_t)(nl - buf) : len;
            size_t l = a_end - a_pos;
            if (l > 0 && buf[a_pos + l - 1] == '\r') l--;
            na++;
            uint64_t ln = line_no + (uint64_t)na;
            if (file_prefix) fprintf(f, "%s-%llu-", file_prefix, (unsigned long long)ln);
            else fprintf(f, "%llu-", (unsigned long long)ln);
            fwrite(buf + a_pos, 1, FARC_MIN(l, (size_t)400), f);
            fputc('\n', f);
            a_pos = nl ? (a_end + 1) : len;
        }
    }
}

/* ---------------- Timer & CPU ---------------- */

double farc_now_sec(void) {
    static LARGE_INTEGER freq = {0};
    LARGE_INTEGER now;
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
}

int farc_get_cpu_count(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors;
    return n > 0 ? n : 1;
}

/* ---------------- String & Unicode ---------------- */

char *farc_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *r = (char *)malloc(n + 1);
    if (r) memcpy(r, s, n + 1);
    return r;
}

char *farc_strndup(const char *s, size_t n) {
    char *r = (char *)malloc(n + 1);
    if (r) {
        memcpy(r, s, n);
        r[n] = '\0';
    }
    return r;
}

wchar_t *farc_utf8_to_wide(const char *s) {
    if (!s) return NULL;
    int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (len <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)len * sizeof(wchar_t));
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, len);
    return w;
}

wchar_t *farc_utf8_to_wide_path(const char *s) {
    wchar_t *w = farc_utf8_to_wide(s);
    if (!w) return NULL;
    size_t len = wcslen(w);
    for (size_t i = 0; i < len; i++) {
        if (w[i] == L'/') w[i] = L'\\';
    }
    if (len < 240 || wcsncmp(w, L"\\\\?\\", 4) == 0) {
        return w;
    }
    DWORD full_len = GetFullPathNameW(w, 0, NULL, NULL);
    if (full_len == 0) return w;
    wchar_t *full = (wchar_t *)malloc(((size_t)full_len + 8) * sizeof(wchar_t));
    if (!full) return w;
    if (GetFullPathNameW(w, full_len, full + 4, NULL) == 0) {
        free(full);
        return w;
    }
    if (full[4] == L'\\' && full[5] == L'\\') {
        wchar_t *unc = (wchar_t *)malloc(((size_t)full_len + 10) * sizeof(wchar_t));
        if (!unc) {
            free(full);
            return w;
        }
        wcscpy(unc, L"\\\\?\\UNC\\");
        wcscat(unc, full + 6);
        free(full);
        free(w);
        return unc;
    }
    full[0] = L'\\'; full[1] = L'\\'; full[2] = L'?'; full[3] = L'\\';
    free(w);
    return full;
}

char *farc_wide_to_utf8(const wchar_t *w) {
    if (!w) return NULL;
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (len <= 0) return NULL;
    char *s = (char *)malloc((size_t)len);
    if (!s) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, len, NULL, NULL);
    return s;
}

char *farc_oem_to_utf8(const char *s, size_t len) {
    if (len == 0) return farc_strdup("");
    int wlen = MultiByteToWideChar(CP_OEMCP, 0, s, (int)len, NULL, 0);
    if (wlen <= 0) return farc_strndup(s, len);
    wchar_t *w = (wchar_t *)malloc(((size_t)wlen + 1) * sizeof(wchar_t));
    if (!w) return NULL;
    MultiByteToWideChar(CP_OEMCP, 0, s, (int)len, w, wlen);
    w[wlen] = L'\0';
    char *u = farc_wide_to_utf8(w);
    free(w);
    return u;
}

/* ---------------- Timestamps ---------------- */

#define EPOCH_DIFF_100NS 116444736000000000ULL

uint64_t farc_filetime_to_unix(FILETIME ft) {
    uint64_t v = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    if (v <= EPOCH_DIFF_100NS) return 0;
    return (v - EPOCH_DIFF_100NS) / 10000000ULL;
}

FILETIME farc_unix_to_filetime(uint64_t t) {
    uint64_t v = t * 10000000ULL + EPOCH_DIFF_100NS;
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(v & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(v >> 32);
    return ft;
}

uint32_t farc_filetime_to_dos(FILETIME ft) {
    FILETIME lft;
    WORD ddate = 0, dtime = 0;
    if (!FileTimeToLocalFileTime(&ft, &lft)) lft = ft;
    if (!FileTimeToDosDateTime(&lft, &ddate, &dtime)) {
        ddate = (1 << 5) | 1;
        dtime = 0;
    }
    return ((uint32_t)ddate << 16) | (uint32_t)dtime;
}

FILETIME farc_dos_to_filetime(uint32_t dos_dt) {
    FILETIME lft = {0, 0}, ft = {0, 0};
    WORD ddate = (WORD)(dos_dt >> 16);
    WORD dtime = (WORD)(dos_dt & 0xFFFF);
    if (DosDateTimeToFileTime(ddate, dtime, &lft)) {
        if (!LocalFileTimeToFileTime(&lft, &ft)) ft = lft;
    }
    return ft;
}

/* ---------------- Glob & .gitignore filter ---------------- */

bool farc_glob_match(const char *pat, const char *str) {
    const char *star_p = NULL;
    const char *star_s = NULL;
    while (*str) {
        if (*pat == '*') {
            star_p = pat++;
            star_s = str;
        } else if (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*str)) {
            pat++;
            str++;
        } else if (star_p) {
            pat = star_p + 1;
            str = ++star_s;
        } else {
            return false;
        }
    }
    while (*pat == '*') pat++;
    return *pat == '\0';
}

bool farc_entry_matches_glob(const char *entry_name, const char *glob_pat) {
    if (!glob_pat || !glob_pat[0]) return true;
    if (!entry_name || !entry_name[0]) return false;

    char norm_name[4096];
    size_t ni = 0;
    const char *p = entry_name;
    while (*p == '/' || *p == '\\') p++;
    if (p[0] == '.' && (p[1] == '/' || p[1] == '\\')) p += 2;
    while (*p && ni + 1 < sizeof(norm_name)) {
        norm_name[ni++] = (*p == '\\') ? '/' : *p;
        p++;
    }
    while (ni > 0 && norm_name[ni - 1] == '/') ni--;
    norm_name[ni] = '\0';

    char norm_pat[1024];
    size_t pi = 0;
    const char *q = glob_pat;
    while (*q == '/' || *q == '\\') q++;
    if (q[0] == '.' && (q[1] == '/' || q[1] == '\\')) q += 2;
    while (*q && pi + 1 < sizeof(norm_pat)) {
        norm_pat[pi++] = (*q == '\\') ? '/' : *q;
        q++;
    }
    while (pi > 0 && norm_pat[pi - 1] == '/') pi--;
    norm_pat[pi] = '\0';
    if (pi == 0) return true;

    if (farc_glob_match(norm_pat, norm_name)) return true;

    /* If pattern has no '/', also match against basename (e.g. --glob "README.md") */
    if (!strchr(norm_pat, '/')) {
        const char *slash = strrchr(norm_name, '/');
        const char *base = slash ? slash + 1 : norm_name;
        if (farc_glob_match(norm_pat, base)) return true;
    }
    return false;
}

typedef struct {
    char *pattern;
    char *base_prefix;
    size_t base_len;
    bool dir_only;
    bool negated;
    bool has_slash;
} gitignore_rule;

typedef struct {
    gitignore_rule *rules;
    size_t count;
    size_t cap;
} gitignore_set;

static void gi_free_from(gitignore_set *gs, size_t mark) {
    for (size_t i = mark; i < gs->count; i++) {
        free(gs->rules[i].pattern);
        free(gs->rules[i].base_prefix);
    }
    gs->count = mark;
}

static void gi_add_rule(gitignore_set *gs, const char *line, size_t len, const char *base_prefix) {
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' ||
                       line[len - 1] == ' '  || line[len - 1] == '\t')) {
        len--;
    }
    while (len > 0 && (*line == ' ' || *line == '\t')) { line++; len--; }
    if (len == 0 || line[0] == '#') return;

    bool neg = false;
    if (line[0] == '!') { neg = true; line++; len--; }
    if (len == 0) return;

    bool dir_only = false;
    if (line[len - 1] == '/') { dir_only = true; len--; }
    if (len == 0) return;

    if (line[0] == '/') { line++; len--; }
    if (len == 0) return;

    if (gs->count == gs->cap) {
        size_t ncap = gs->cap ? gs->cap * 2 : 64;
        gitignore_rule *nr = (gitignore_rule *)realloc(gs->rules, ncap * sizeof(*nr));
        if (!nr) return;
        gs->rules = nr;
        gs->cap = ncap;
    }
    gitignore_rule *r = &gs->rules[gs->count++];
    r->pattern = farc_strndup(line, len);
    if (base_prefix && base_prefix[0]) {
        size_t bl = strlen(base_prefix);
        while (bl > 0 && base_prefix[bl - 1] == '/') bl--;
        r->base_prefix = bl > 0 ? farc_strndup(base_prefix, bl) : NULL;
        r->base_len = r->base_prefix ? bl : 0;
    } else {
        r->base_prefix = NULL;
        r->base_len = 0;
    }
    r->dir_only = dir_only;
    r->negated = neg;
    r->has_slash = (memchr(line, '/', len) != NULL);
}

static void gi_load_file(gitignore_set *gs, const char *disk_dir_u8, const char *arc_prefix) {
    size_t dlen = strlen(disk_dir_u8);
    char *gpath = (char *)malloc(dlen + 16);
    if (!gpath) return;
    snprintf(gpath, dlen + 16, "%s\\.gitignore", disk_dir_u8);
    wchar_t *wp = farc_utf8_to_wide_path(gpath);
    free(gpath);
    if (!wp) return;

    HANDLE hf = CreateFileW(wp, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wp);
    if (hf == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER fsz;
    if (GetFileSizeEx(hf, &fsz) && fsz.QuadPart > 0 && fsz.QuadPart <= 512 * 1024) {
        char *buf = (char *)malloc((size_t)fsz.QuadPart + 1);
        if (buf) {
            size_t got = 0;
            if (farc_read_all(hf, buf, (size_t)fsz.QuadPart, &got)) {
                buf[got] = '\0';
                const char *p = buf;
                while (*p) {
                    const char *nl = strchr(p, '\n');
                    size_t llen = nl ? (size_t)(nl - p) : strlen(p);
                    gi_add_rule(gs, p, llen, arc_prefix);
                    p = nl ? nl + 1 : p + llen;
                }
            }
            free(buf);
        }
    }
    CloseHandle(hf);
}

static bool gi_is_builtin_ignored(const char *name, bool is_dir) {
    if (is_dir) {
        static const char *const skip_dirs[] = {
            ".git", "node_modules", "__pycache__", ".venv", "venv",
            ".mypy_cache", ".pytest_cache", ".ruff_cache", ".next",
            ".nuxt", ".vs", ".idea", "target", ".gradle", ".cache"
        };
        for (size_t i = 0; i < sizeof(skip_dirs) / sizeof(skip_dirs[0]); i++) {
            if (_stricmp(name, skip_dirs[i]) == 0) return true;
        }
    } else {
        if (_stricmp(name, ".DS_Store") == 0 || _stricmp(name, "Thumbs.db") == 0) return true;
        if (farc_glob_match("*.pyc", name) || farc_glob_match("*.pyo", name) ||
            farc_glob_match("*.tmp", name)) {
            return true;
        }
    }
    return false;
}

static bool gi_should_ignore(const gitignore_set *gs, const char *name,
                             const char *rel_path, bool is_dir) {
    bool ignored = gi_is_builtin_ignored(name, is_dir);
    for (size_t i = 0; i < gs->count; i++) {
        const gitignore_rule *r = &gs->rules[i];
        if (!r->pattern) continue;
        if (r->dir_only && !is_dir) continue;

        /* Compute path relative to the directory that owned this .gitignore */
        const char *sub_rel = rel_path;
        if (r->base_prefix && r->base_len > 0) {
            if (_strnicmp(rel_path, r->base_prefix, r->base_len) != 0 ||
                rel_path[r->base_len] != '/') {
                continue;
            }
            sub_rel = rel_path + r->base_len + 1;
        }

        bool matched = false;
        if (r->has_slash) {
            matched = farc_glob_match(r->pattern, sub_rel);
        } else {
            matched = farc_glob_match(r->pattern, name);
        }
        if (matched) ignored = !r->negated;
    }
    return ignored;
}

/* ---------------- File list & Win32 recursive scan ---------------- */

void farc_file_list_init(farc_file_list *fl) {
    memset(fl, 0, sizeof(*fl));
}

void farc_file_list_free(farc_file_list *fl) {
    if (!fl) return;
    for (size_t i = 0; i < fl->count; i++) {
        free(fl->items[i].disk_path);
        free(fl->items[i].arc_path);
    }
    free(fl->items);
    memset(fl, 0, sizeof(*fl));
}

static int file_list_push(farc_file_list *fl, const char *disk, const char *arc,
                          uint64_t size, FILETIME mtime, uint32_t attrs, bool is_dir) {
    if (fl->count == fl->cap) {
        size_t ncap = fl->cap ? fl->cap * 2 : 256;
        farc_file_entry *ni = (farc_file_entry *)realloc(fl->items, ncap * sizeof(*ni));
        if (!ni) return -1;
        fl->items = ni;
        fl->cap = ncap;
    }
    farc_file_entry *e = &fl->items[fl->count++];
    e->disk_path = farc_strdup(disk);
    e->arc_path = farc_strdup(arc);
    e->size = is_dir ? 0 : size;
    e->mtime_unix = farc_filetime_to_unix(mtime);
    e->dos_time = farc_filetime_to_dos(mtime);
    e->win_attrs = attrs;
    e->is_dir = is_dir;
    if (!e->disk_path || !e->arc_path) return -1;
    if (!is_dir) fl->total_bytes += size;
    return 0;
}

static int scan_dir_recursive(const wchar_t *disk_dir_w, const char *disk_dir_u8,
                              const char *arc_prefix, farc_file_list *out,
                              gitignore_set *gi) {
    size_t gi_mark = gi ? gi->count : 0;
    if (gi) gi_load_file(gi, disk_dir_u8, arc_prefix);

    size_t dlen = wcslen(disk_dir_w);
    wchar_t *pattern = (wchar_t *)malloc((dlen + 4) * sizeof(wchar_t));
    if (!pattern) {
        if (gi) gi_free_from(gi, gi_mark);
        return -1;
    }
    memcpy(pattern, disk_dir_w, dlen * sizeof(wchar_t));
    if (dlen > 0 && pattern[dlen - 1] != L'\\') {
        pattern[dlen++] = L'\\';
    }
    pattern[dlen] = L'*';
    pattern[dlen + 1] = L'\0';

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pattern, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL,
                                FIND_FIRST_EX_LARGE_FETCH);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (gi) gi_free_from(gi, gi_mark);
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_NO_MORE_FILES) return 0;
        return -1;
    }

    int rc = 0;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
            continue;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            continue;
        }

        char *name_u8 = farc_wide_to_utf8(fd.cFileName);
        if (!name_u8) { rc = -1; break; }

        bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        size_t disk_u8_len = strlen(disk_dir_u8);
        size_t name_len = strlen(name_u8);
        size_t pref_len = arc_prefix ? strlen(arc_prefix) : 0;

        char *child_arc = (char *)malloc(pref_len + name_len + 3);
        if (!child_arc) { free(name_u8); rc = -1; break; }
        if (pref_len > 0) {
            memcpy(child_arc, arc_prefix, pref_len);
            if (arc_prefix[pref_len - 1] != '/') {
                child_arc[pref_len] = '/';
                memcpy(child_arc + pref_len + 1, name_u8, name_len + 1);
            } else {
                memcpy(child_arc + pref_len, name_u8, name_len + 1);
            }
        } else {
            memcpy(child_arc, name_u8, name_len + 1);
        }

        if (gi && gi_should_ignore(gi, name_u8, child_arc, is_dir)) {
            out->skipped_count++;
            free(name_u8);
            free(child_arc);
            continue;
        }

        char *child_disk = (char *)malloc(disk_u8_len + name_len + 2);
        if (!child_disk) { free(name_u8); free(child_arc); rc = -1; break; }
        memcpy(child_disk, disk_dir_u8, disk_u8_len);
        size_t pos = disk_u8_len;
        if (pos > 0 && child_disk[pos - 1] != '\\' && child_disk[pos - 1] != '/') {
            child_disk[pos++] = '\\';
        }
        memcpy(child_disk + pos, name_u8, name_len + 1);

        if (is_dir) {
            size_t alen = strlen(child_arc);
            char *dir_arc = (char *)malloc(alen + 2);
            if (!dir_arc) {
                free(name_u8); free(child_disk); free(child_arc);
                rc = -1; break;
            }
            memcpy(dir_arc, child_arc, alen);
            dir_arc[alen] = '/';
            dir_arc[alen + 1] = '\0';

            rc = file_list_push(out, child_disk, dir_arc, 0,
                                fd.ftLastWriteTime, fd.dwFileAttributes, true);
            free(dir_arc);
            if (rc == 0) {
                wchar_t *child_disk_w = farc_utf8_to_wide_path(child_disk);
                if (!child_disk_w) {
                    rc = -1;
                } else {
                    rc = scan_dir_recursive(child_disk_w, child_disk, child_arc, out, gi);
                    free(child_disk_w);
                }
            }
        } else {
            uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            rc = file_list_push(out, child_disk, child_arc, fsz,
                                fd.ftLastWriteTime, fd.dwFileAttributes, false);
        }

        free(name_u8);
        free(child_disk);
        free(child_arc);
        if (rc != 0) break;
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    if (gi) gi_free_from(gi, gi_mark);
    return rc;
}

static const char *path_basename(const char *p) {
    const char *last = p;
    for (const char *q = p; *q; q++) {
        if (*q == '\\' || *q == '/') last = q + 1;
    }
    return last;
}

int farc_scan_inputs(const char *const *inputs, int n_inputs,
                     farc_file_list *out, bool use_gitignore) {
    gitignore_set gi_storage;
    memset(&gi_storage, 0, sizeof(gi_storage));
    gitignore_set *gi = use_gitignore ? &gi_storage : NULL;

    int rc = 0;
    for (int i = 0; i < n_inputs && rc == 0; i++) {
        char *clean = farc_strdup(inputs[i]);
        if (!clean) { rc = -1; break; }
        size_t len = strlen(clean);
        while (len > 1 && (clean[len - 1] == '\\' || clean[len - 1] == '/')) {
            if (len == 3 && clean[1] == ':') break;
            clean[--len] = '\0';
        }

        wchar_t *wpath = farc_utf8_to_wide_path(clean);
        if (!wpath) { free(clean); rc = -1; break; }

        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad)) {
            DWORD err = GetLastError();
            farc_err("farc: cannot access '%s' (err=%lu)\n",
                     clean, (unsigned long)err);
            free(wpath);
            free(clean);
            rc = -1;
            break;
        }

        bool is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (is_dir) {
            const char *base = path_basename(clean);
            bool strip_root = (strcmp(clean, ".") == 0 || strcmp(base, "") == 0 ||
                               strcmp(base, ".") == 0 || (len == 3 && clean[1] == ':'));
            const char *prefix = strip_root ? "" : base;
            if (!strip_root) {
                char *dir_arc = (char *)malloc(strlen(prefix) + 2);
                if (!dir_arc) { free(wpath); free(clean); rc = -1; break; }
                sprintf(dir_arc, "%s/", prefix);
                rc = file_list_push(out, clean, dir_arc, 0,
                                    fad.ftLastWriteTime, fad.dwFileAttributes, true);
                free(dir_arc);
            }
            if (rc == 0) {
                rc = scan_dir_recursive(wpath, clean, prefix, out, gi);
            }
        } else {
            const char *base = path_basename(clean);
            uint64_t fsz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            rc = file_list_push(out, clean, base, fsz,
                                fad.ftLastWriteTime, fad.dwFileAttributes, false);
        }
        free(wpath);
        free(clean);
    }

    if (gi) {
        gi_free_from(gi, 0);
        free(gi->rules);
    }
    return rc;
}

/* ---------------- Path sanitization & matching & dir cache ---------------- */

static bool is_win_reserved_segment(const char *seg, size_t len) {
    /* Reject trailing space or dot (Windows silently strips them -> path confusion) */
    if (len == 0 || seg[len - 1] == ' ' || seg[len - 1] == '.') return true;
    /* Check stem before first dot against DOS/Win32 reserved device names */
    size_t stem = 0;
    while (stem < len && seg[stem] != '.') stem++;
    if (stem == 3) {
        if (_strnicmp(seg, "CON", 3) == 0 || _strnicmp(seg, "PRN", 3) == 0 ||
            _strnicmp(seg, "AUX", 3) == 0 || _strnicmp(seg, "NUL", 3) == 0) {
            return true;
        }
    } else if (stem == 4) {
        if ((_strnicmp(seg, "COM", 3) == 0 || _strnicmp(seg, "LPT", 3) == 0) &&
            seg[3] >= '1' && seg[3] <= '9') {
            return true;
        }
    }
    return false;
}

bool farc_sanitize_arc_path(const char *in, char *out, size_t out_cap) {
    if (!in || !out || out_cap == 0) return false;
    if (isalpha((unsigned char)in[0]) && in[1] == ':') return false;

    const char *p = in;
    while (*p == '/' || *p == '\\') p++;

    size_t o = 0;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;

        const char *seg_start = p;
        while (*p && *p != '/' && *p != '\\') p++;
        size_t seg_len = (size_t)(p - seg_start);

        if (seg_len == 1 && seg_start[0] == '.') continue;
        if (seg_len == 2 && seg_start[0] == '.' && seg_start[1] == '.') return false;
        if (is_win_reserved_segment(seg_start, seg_len)) return false;
        for (size_t k = 0; k < seg_len; k++) {
            unsigned char ch = (unsigned char)seg_start[k];
            /* Reject control chars, NTFS ADS ':', and illegal Win32 filename chars */
            if (ch < 0x20 || ch == ':' || ch == '<' || ch == '>' ||
                ch == '"' || ch == '|' || ch == '?' || ch == '*') {
                return false;
            }
        }
        if (o > 0) {
            if (o + 1 >= out_cap) return false;
            out[o++] = '/';
        }
        if (o + seg_len >= out_cap) return false;
        memcpy(out + o, seg_start, seg_len);
        o += seg_len;
    }
    out[o] = '\0';
    return o > 0;
}

bool farc_arc_path_match(const char *entry_name, const char *query) {
    if (!entry_name || !query) return false;
    char a[4096], b[4096];
    if (!farc_sanitize_arc_path(entry_name, a, sizeof(a))) return false;
    if (!farc_sanitize_arc_path(query, b, sizeof(b))) return false;
    return _stricmp(a, b) == 0;
}

char *farc_join_path(const char *base, const char *rel) {
    size_t blen = base ? strlen(base) : 0;
    size_t rlen = rel ? strlen(rel) : 0;
    if (blen == 0 || (blen == 1 && base[0] == '.')) {
        char *r = farc_strdup(rel);
        if (r) {
            for (char *p = r; *p; p++) if (*p == '/') *p = '\\';
        }
        return r;
    }
    char *res = (char *)malloc(blen + rlen + 2);
    if (!res) return NULL;
    memcpy(res, base, blen);
    size_t pos = blen;
    while (pos > 0 && (res[pos - 1] == '\\' || res[pos - 1] == '/')) {
        if (pos == 3 && res[1] == ':') break;
        pos--;
    }
    if (rlen > 0) {
        if (pos > 0 && res[pos - 1] != '\\') res[pos++] = '\\';
        for (size_t i = 0; i < rlen; i++) {
            res[pos++] = (rel[i] == '/') ? '\\' : rel[i];
        }
    }
    res[pos] = '\0';
    return res;
}

static uint64_t fnv1a_str(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

static bool streq_ci(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return false;
    }
    return *a == *b;
}

void farc_dir_cache_init(farc_dir_cache *c) {
    c->cap = 256;
    c->count = 0;
    c->keys = (char **)calloc(c->cap, sizeof(char *));
}

void farc_dir_cache_free(farc_dir_cache *c) {
    if (!c || !c->keys) return;
    for (size_t i = 0; i < c->cap; i++) free(c->keys[i]);
    free(c->keys);
    c->keys = NULL;
    c->cap = c->count = 0;
}

bool farc_dir_cache_has(const farc_dir_cache *c, const char *key) {
    if (!c || !c->keys || c->cap == 0) return false;
    size_t mask = c->cap - 1;
    size_t idx = (size_t)fnv1a_str(key) & mask;
    while (c->keys[idx]) {
        if (streq_ci(c->keys[idx], key)) return true;
        idx = (idx + 1) & mask;
    }
    return false;
}

void farc_dir_cache_add(farc_dir_cache *c, const char *key) {
    if (!c || !c->keys) return;
    if ((c->count + 1) * 2 >= c->cap) {
        size_t ncap = c->cap * 2;
        char **nkeys = (char **)calloc(ncap, sizeof(char *));
        if (!nkeys) return;
        size_t nmask = ncap - 1;
        for (size_t i = 0; i < c->cap; i++) {
            if (c->keys[i]) {
                size_t idx = (size_t)fnv1a_str(c->keys[i]) & nmask;
                while (nkeys[idx]) idx = (idx + 1) & nmask;
                nkeys[idx] = c->keys[i];
            }
        }
        free(c->keys);
        c->keys = nkeys;
        c->cap = ncap;
    }
    size_t mask = c->cap - 1;
    size_t idx = (size_t)fnv1a_str(key) & mask;
    while (c->keys[idx]) {
        if (streq_ci(c->keys[idx], key)) return;
        idx = (idx + 1) & mask;
    }
    c->keys[idx] = farc_strdup(key);
    c->count++;
}

int farc_mkdir_p_cached(const char *dir_utf8, farc_dir_cache *cache) {
    if (!dir_utf8 || !dir_utf8[0] || strcmp(dir_utf8, ".") == 0) return 0;
    if (cache && farc_dir_cache_has(cache, dir_utf8)) return 0;

    char *tmp = farc_strdup(dir_utf8);
    if (!tmp) return -1;
    size_t len = strlen(tmp);
    for (size_t i = 0; i < len; i++) {
        if (tmp[i] == '/') tmp[i] = '\\';
    }
    while (len > 1 && tmp[len - 1] == '\\') {
        if (len == 3 && tmp[1] == ':') break;
        tmp[--len] = '\0';
    }
    if (cache && farc_dir_cache_has(cache, tmp)) {
        free(tmp);
        return 0;
    }

    wchar_t *wfull = farc_utf8_to_wide_path(tmp);
    if (wfull) {
        if (CreateDirectoryW(wfull, NULL) || GetLastError() == ERROR_ALREADY_EXISTS) {
            free(wfull);
            if (cache) farc_dir_cache_add(cache, tmp);
            free(tmp);
            return 0;
        }
        free(wfull);
    }

    size_t start = 0;
    if (len >= 2 && tmp[1] == ':') start = 3;
    for (size_t i = start; i <= len; i++) {
        if (tmp[i] == '\\' || tmp[i] == '\0') {
            if (i == 0) continue;
            char saved = tmp[i];
            tmp[i] = '\0';
            if (!cache || !farc_dir_cache_has(cache, tmp)) {
                wchar_t *w = farc_utf8_to_wide_path(tmp);
                if (!w) { free(tmp); return -1; }
                BOOL ok = CreateDirectoryW(w, NULL);
                DWORD err = ok ? 0 : GetLastError();
                free(w);
                if (!ok && err != ERROR_ALREADY_EXISTS) {
                    free(tmp);
                    return -1;
                }
                if (cache) farc_dir_cache_add(cache, tmp);
            }
            tmp[i] = saved;
        }
    }
    free(tmp);
    return 0;
}

int farc_ensure_safe_extract_path(const char *out_root, const char *safe_rel,
                                  bool is_dir, farc_dir_cache *cache) {
    if (!safe_rel || !safe_rel[0]) return -1;
    if (out_root && out_root[0] && strcmp(out_root, ".") != 0) {
        if (farc_mkdir_p_cached(out_root, cache) != 0) return -1;
    }

    char *full = farc_join_path(out_root, safe_rel);
    if (!full) return -1;

    /* Compute starting offset strictly below out_root so junctions inside
     * out_root (e.g. malicious pre-planted directory junction or file symlink)
     * are rejected without breaking user-chosen roots like junctioned %TEMP%. */
    size_t full_len = strlen(full);
    size_t rel_len = strlen(safe_rel);
    size_t rel_start = (full_len > rel_len) ? (full_len - rel_len) : 0;

    for (size_t i = rel_start; i <= full_len; i++) {
        bool at_end = (i == full_len);
        if (!at_end && full[i] != '\\') continue;
        if (at_end && !is_dir) break;

        char saved = full[i];
        full[i] = '\0';
        if (!cache || !farc_dir_cache_has(cache, full)) {
            wchar_t *w = farc_utf8_to_wide_path(full);
            if (!w) { free(full); return -1; }
            BOOL ok = CreateDirectoryW(w, NULL);
            if (!ok) {
                DWORD err = GetLastError();
                if (err != ERROR_ALREADY_EXISTS) {
                    free(w); free(full);
                    return -1;
                }
                DWORD attrs = GetFileAttributesW(w);
                if (attrs == INVALID_FILE_ATTRIBUTES ||
                    !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
                    (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    farc_err("farc: refusing to extract through reparse point/non-dir '%s'\n", full);
                    free(w); free(full);
                    return -1;
                }
            }
            free(w);
            if (cache) farc_dir_cache_add(cache, full);
        }
        full[i] = saved;
    }

    if (!is_dir) {
        wchar_t *wf = farc_utf8_to_wide_path(full);
        if (!wf) { free(full); return -1; }
        DWORD attrs = GetFileAttributesW(wf);
        free(wf);
        if (attrs != INVALID_FILE_ATTRIBUTES &&
            (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
            farc_err("farc: refusing to overwrite reparse point/directory '%s'\n", full);
            free(full);
            return -1;
        }
    }

    free(full);
    return 0;
}

int farc_ensure_parent_dirs(const char *file_path_utf8, farc_dir_cache *cache) {
    const char *last_sep = NULL;
    for (const char *p = file_path_utf8; *p; p++) {
        if (*p == '\\' || *p == '/') last_sep = p;
    }
    if (!last_sep || last_sep == file_path_utf8) return 0;
    size_t plen = (size_t)(last_sep - file_path_utf8);
    if (plen == 2 && file_path_utf8[1] == ':') return 0;
    char *parent = farc_strndup(file_path_utf8, plen);
    if (!parent) return -1;
    int rc = farc_mkdir_p_cached(parent, cache);
    free(parent);
    return rc;
}

/* ---------------- Low-level & Buffered Win32 I/O ---------------- */

bool farc_write_all(HANDLE h, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        DWORD chunk = (len > (64U * 1024U * 1024U)) ? (64U * 1024U * 1024U) : (DWORD)len;
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, NULL) || written == 0) {
            return false;
        }
        p += written;
        len -= written;
    }
    return true;
}

bool farc_read_all(HANDLE h, void *buf, size_t len, size_t *out_read) {
    uint8_t *p = (uint8_t *)buf;
    size_t total = 0;
    while (total < len) {
        size_t rem = len - total;
        DWORD chunk = (rem > (64U * 1024U * 1024U)) ? (64U * 1024U * 1024U) : (DWORD)rem;
        DWORD got = 0;
        if (!ReadFile(h, p + total, chunk, &got, NULL)) {
            return false;
        }
        if (got == 0) break;
        total += got;
    }
    if (out_read) *out_read = total;
    return true;
}

void farc_set_file_mtime_ft(HANDLE h, FILETIME ft) {
    if (ft.dwLowDateTime != 0 || ft.dwHighDateTime != 0) {
        SetFileTime(h, NULL, NULL, &ft);
    }
}

bool farc_get_file_size(const char *path_utf8, uint64_t *out_size) {
    wchar_t *w = farc_utf8_to_wide_path(path_utf8);
    if (!w) return false;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &fad);
    free(w);
    if (!ok) return false;
    *out_size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    return true;
}

bool farc_is_directory(const char *path_utf8) {
    wchar_t *w = farc_utf8_to_wide_path(path_utf8);
    if (!w) return false;
    DWORD attr = GetFileAttributesW(w);
    free(w);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

int farc_bw_init(farc_buf_writer *bw, HANDLE h, size_t buf_size) {
    bw->handle = h;
    bw->cap = buf_size;
    bw->used = 0;
    bw->file_pos = 0;
    bw->error = false;
    bw->buf = (uint8_t *)malloc(buf_size);
    return bw->buf ? 0 : -1;
}

int farc_bw_flush(farc_buf_writer *bw) {
    if (bw->error) return -1;
    if (bw->used > 0) {
        if (!farc_write_all(bw->handle, bw->buf, bw->used)) {
            bw->error = true;
            return -1;
        }
        bw->used = 0;
    }
    return 0;
}

int farc_bw_write(farc_buf_writer *bw, const void *data, size_t len) {
    if (bw->error) return -1;
    if (len == 0) return 0;
    const uint8_t *p = (const uint8_t *)data;
    if (bw->used + len <= bw->cap) {
        memcpy(bw->buf + bw->used, p, len);
        bw->used += len;
        bw->file_pos += len;
        return 0;
    }
    if (farc_bw_flush(bw) != 0) return -1;
    if (len >= bw->cap) {
        if (!farc_write_all(bw->handle, p, len)) {
            bw->error = true;
            return -1;
        }
        bw->file_pos += len;
        return 0;
    }
    memcpy(bw->buf, p, len);
    bw->used = len;
    bw->file_pos += len;
    return 0;
}

int farc_bw_pwrite(farc_buf_writer *bw, uint64_t offset, const void *data, size_t len) {
    if (farc_bw_flush(bw) != 0) return -1;
    LARGE_INTEGER li, end_li;
    li.QuadPart = (LONGLONG)offset;
    end_li.QuadPart = (LONGLONG)bw->file_pos;
    if (!SetFilePointerEx(bw->handle, li, NULL, FILE_BEGIN)) {
        bw->error = true;
        return -1;
    }
    bool ok = farc_write_all(bw->handle, data, len);
    if (!SetFilePointerEx(bw->handle, end_li, NULL, FILE_BEGIN) || !ok) {
        bw->error = true;
        return -1;
    }
    return 0;
}

void farc_bw_free(farc_buf_writer *bw) {
    free(bw->buf);
    bw->buf = NULL;
    bw->cap = bw->used = 0;
}

/* ---------------- AI-Agent Helpers (JSON, cat slicing, fast grep) ---------------- */

void farc_json_print_str_n(FILE *f, const char *s, size_t n) {
    fputc('"', f);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\b': fputs("\\b", f); break;
            case '\f': fputs("\\f", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            default:
                if (c < 0x20) {
                    fprintf(f, "\\u%04x", (unsigned)c);
                } else {
                    fputc((int)c, f);
                }
                break;
        }
    }
    fputc('"', f);
}

void farc_json_print_str(FILE *f, const char *s) {
    if (!s) { fputs("\"\"", f); return; }
    farc_json_print_str_n(f, s, strlen(s));
}

bool farc_is_binary_buf(const uint8_t *buf, size_t len) {
    size_t check = FARC_MIN(len, (size_t)4096);
    return memchr(buf, 0, check) != NULL;
}

void farc_emit_cat_output(const char *entry_name, const uint8_t *buf, size_t len,
                          const farc_opts *opts) {
    uint64_t lstart = opts ? opts->line_start : 0;
    uint64_t lend   = opts ? opts->line_end : 0;
    bool sliced = (lstart > 0 || lend > 0);
    if (lstart == 0) lstart = 1;

    const uint8_t *slice_ptr = buf;
    size_t slice_len = len;
    uint64_t total_lines = 0;

    if (sliced) {
        size_t s_off = len, e_off = len;
        uint64_t cur_line = 1;
        size_t pos = 0;
        while (pos < len) {
            if (cur_line == lstart && s_off == len) s_off = pos;
            const uint8_t *nl = (const uint8_t *)memchr(buf + pos, '\n', len - pos);
            size_t next_pos = nl ? (size_t)(nl - buf) + 1 : len;
            if (lend > 0 && cur_line == lend) {
                e_off = next_pos;
            }
            cur_line++;
            pos = next_pos;
        }
        total_lines = cur_line - 1;
        if (s_off > len) s_off = len;
        if (lend == 0 || e_off > len) e_off = len;
        if (e_off < s_off) e_off = s_off;
        slice_ptr = buf + s_off;
        slice_len = e_off - s_off;
    }

    if (opts && opts->json_mode) {
        fputs("{\"ok\":true,\"file\":", stdout);
        farc_json_print_str(stdout, entry_name ? entry_name : "");
        fprintf(stdout, ",\"size\":%llu,\"returned_bytes\":%llu",
                (unsigned long long)len, (unsigned long long)slice_len);
        if (sliced) {
            fprintf(stdout, ",\"line_start\":%llu,\"line_end\":%llu,\"total_lines\":%llu",
                    (unsigned long long)lstart,
                    (unsigned long long)(lend ? lend : total_lines),
                    (unsigned long long)total_lines);
        }
        fputs(",\"content\":", stdout);
        farc_json_print_str_n(stdout, (const char *)slice_ptr, slice_len);
        fputs("}\n", stdout);
    } else if (slice_len > 0) {
        fwrite(slice_ptr, 1, slice_len, stdout);
        fflush(stdout);
    }
}

const uint8_t *farc_memmem_ci(const uint8_t *hay, size_t hlen,
                              const uint8_t *needle, size_t nlen, bool ignore_case) {
    if (nlen == 0) return hay;
    if (hlen < nlen) return NULL;
    if (!ignore_case) {
        const uint8_t *p = hay;
        size_t rem = hlen - nlen + 1;
        uint8_t first = needle[0];
        while (rem > 0) {
            const uint8_t *hit = (const uint8_t *)memchr(p, first, rem);
            if (!hit) return NULL;
            if (nlen == 1 || memcmp(hit + 1, needle + 1, nlen - 1) == 0) return hit;
            size_t adv = (size_t)(hit - p) + 1;
            p += adv;
            rem -= adv;
        }
        return NULL;
    } else {
        uint8_t f0 = (uint8_t)tolower(needle[0]);
        uint8_t f1 = (uint8_t)toupper(needle[0]);
        size_t limit = hlen - nlen + 1;
        for (size_t i = 0; i < limit; i++) {
            uint8_t c = hay[i];
            if (c == f0 || c == f1) {
                size_t j = 1;
                while (j < nlen && tolower(hay[i + j]) == tolower(needle[j])) j++;
                if (j == nlen) return hay + i;
            }
        }
        return NULL;
    }
}

/* ---------------- CRC-32 Combine (GF(2) matrix squaring) ---------------- */

static uint32_t gf2_matrix_times(const uint32_t *mat, uint32_t vec) {
    uint32_t sum = 0;
    while (vec) {
        if (vec & 1U) sum ^= *mat;
        vec >>= 1;
        mat++;
    }
    return sum;
}

static void gf2_matrix_square(uint32_t *square, const uint32_t *mat) {
    for (int n = 0; n < 32; n++) {
        square[n] = gf2_matrix_times(mat, mat[n]);
    }
}

uint32_t farc_crc32_combine(uint32_t crc1, uint32_t crc2, uint64_t len2) {
    if (len2 == 0) return crc1;
    uint32_t odd[32];
    uint32_t even[32];
    odd[0] = 0xEDB88320U;
    uint32_t row = 1;
    for (int n = 1; n < 32; n++) {
        odd[n] = row;
        row <<= 1;
    }
    gf2_matrix_square(even, odd);
    gf2_matrix_square(odd, even);

    do {
        gf2_matrix_square(even, odd);
        if (len2 & 1ULL) crc1 = gf2_matrix_times(even, crc1);
        len2 >>= 1;
        if (len2 == 0) break;

        gf2_matrix_square(odd, even);
        if (len2 & 1ULL) crc1 = gf2_matrix_times(odd, crc1);
        len2 >>= 1;
    } while (len2 != 0);

    return crc1 ^ crc2;
}

/* ---------------- Pretty Formatting ---------------- */

const char *farc_fmt_bytes(uint64_t bytes, char *buf, size_t cap) {
    if (bytes < 1024ULL) {
        snprintf(buf, cap, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        snprintf(buf, cap, "%.1f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, cap, "%.2f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(buf, cap, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}
