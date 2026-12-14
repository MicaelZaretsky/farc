#include "gz_stream.h"
#include "libdeflate.h"

#define GZS_IN_CAP     (256U * 1024U)
#define GZS_WIN_SIZE   65536U
#define GZS_WIN_MASK   (GZS_WIN_SIZE - 1U)
#define GZS_FAST_BITS  9U
#define GZS_FAST_SIZE  (1U << GZS_FAST_BITS)
#define GZS_FAST_MASK  (GZS_FAST_SIZE - 1U)
#define GZS_MAX_BITS   15U

typedef struct {
    uint16_t fast[GZS_FAST_SIZE]; /* (sym << 4) | len, or 0 for slow path */
    uint16_t counts[GZS_MAX_BITS + 1];
    uint16_t syms[320];
    uint32_t first_code[GZS_MAX_BITS + 1];
    uint16_t first_sym[GZS_MAX_BITS + 1];
    uint16_t max_len;
} huff_tab;

typedef enum {
    ST_GZ_HDR = 0,
    ST_BLOCK_HDR,
    ST_STORED,
    ST_HUFF,
    ST_GZ_TRAILER,
    ST_EOF,
    ST_ERR
} gz_state;

struct farc_gz_stream {
    HANDLE hin;
    const uint8_t *mmap_base;
    uint64_t mmap_size;
    uint64_t mmap_off;

    uint8_t *in_buf;
    const uint8_t *in_ptr;
    size_t in_pos;
    size_t in_len;
    bool in_eof;

    uint64_t bitbuf;
    unsigned bitcnt;

    uint8_t win[GZS_WIN_SIZE];
    uint32_t rpos;       /* next byte to return to caller */
    uint32_t wpos;       /* next byte to write decoded data */
    uint64_t member_out; /* total uncompressed bytes produced in current member */
    uint32_t member_crc;

    gz_state state;
    bool bfinal;
    uint32_t stored_rem;
    huff_tab lit_tab;
    huff_tab dist_tab;
    bool has_members;
};

static const uint16_t LEN_BASE[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t LEN_EXTRA[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t DIST_BASE[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
    8193, 12289, 16385, 24577
};
static const uint8_t DIST_EXTRA[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};
static const uint8_t CLEN_ORDER[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

static bool in_refill(farc_gz_stream *gs) {
    if (gs->in_pos < gs->in_len) return true;
    if (gs->in_eof) return false;
    if (gs->mmap_base) {
        if (gs->mmap_off >= gs->mmap_size) {
            gs->in_eof = true;
            return false;
        }
        size_t chunk = (size_t)FARC_MIN(gs->mmap_size - gs->mmap_off, (uint64_t)(4U * 1024U * 1024U));
        gs->in_ptr = gs->mmap_base + gs->mmap_off;
        gs->in_pos = 0;
        gs->in_len = chunk;
        gs->mmap_off += chunk;
        return true;
    }
    DWORD got = 0;
    if (!ReadFile(gs->hin, gs->in_buf, GZS_IN_CAP, &got, NULL) || got == 0) {
        gs->in_eof = true;
        return false;
    }
    gs->in_ptr = gs->in_buf;
    gs->in_pos = 0;
    gs->in_len = got;
    return true;
}

static inline void bit_fill(farc_gz_stream *gs, unsigned need) {
    while (gs->bitcnt < need) {
        if (gs->in_pos >= gs->in_len) {
            if (!in_refill(gs)) break;
        }
        gs->bitbuf |= ((uint64_t)gs->in_ptr[gs->in_pos++]) << gs->bitcnt;
        gs->bitcnt += 8;
    }
}

static inline bool read_bits(farc_gz_stream *gs, unsigned n, uint32_t *out) {
    if (n == 0) { *out = 0; return true; }
    if (gs->bitcnt < n) bit_fill(gs, n);
    if (gs->bitcnt < n) return false;
    *out = (uint32_t)(gs->bitbuf & ((1ULL << n) - 1ULL));
    gs->bitbuf >>= n;
    gs->bitcnt -= n;
    return true;
}

static inline void align_byte(farc_gz_stream *gs) {
    unsigned drop = gs->bitcnt & 7U;
    gs->bitbuf >>= drop;
    gs->bitcnt -= drop;
}

static bool read_aligned_byte(farc_gz_stream *gs, uint8_t *out) {
    if (gs->bitcnt >= 8) {
        *out = (uint8_t)(gs->bitbuf & 0xFFU);
        gs->bitbuf >>= 8;
        gs->bitcnt -= 8;
        return true;
    }
    if (gs->in_pos >= gs->in_len) {
        if (!in_refill(gs)) return false;
    }
    *out = gs->in_ptr[gs->in_pos++];
    return true;
}

static bool read_aligned_bytes(farc_gz_stream *gs, uint8_t *dst, size_t n) {
    while (n > 0 && gs->bitcnt >= 8) {
        *dst++ = (uint8_t)(gs->bitbuf & 0xFFU);
        gs->bitbuf >>= 8;
        gs->bitcnt -= 8;
        n--;
    }
    while (n > 0) {
        if (gs->in_pos >= gs->in_len) {
            if (!in_refill(gs)) return false;
        }
        size_t take = FARC_MIN(n, gs->in_len - gs->in_pos);
        memcpy(dst, gs->in_ptr + gs->in_pos, take);
        gs->in_pos += take;
        dst += take;
        n -= take;
    }
    return true;
}

static bool has_more_input(farc_gz_stream *gs) {
    if (gs->bitcnt >= 8) return true;
    if (gs->in_pos < gs->in_len) return true;
    return in_refill(gs);
}

static uint32_t reverse_bits(uint32_t code, unsigned bits) {
    uint32_t rev = 0;
    for (unsigned i = 0; i < bits; i++) {
        rev = (rev << 1) | (code & 1U);
        code >>= 1;
    }
    return rev;
}

static int huff_build(huff_tab *t, const uint8_t *lens, unsigned nsyms, bool allow_empty) {
    memset(t->fast, 0, sizeof(t->fast));
    memset(t->counts, 0, sizeof(t->counts));
    t->max_len = 0;

    unsigned total_used = 0;
    for (unsigned i = 0; i < nsyms; i++) {
        if (lens[i] > GZS_MAX_BITS) return -1;
        if (lens[i] > 0) {
            t->counts[lens[i]]++;
            if (lens[i] > t->max_len) t->max_len = lens[i];
            total_used++;
        }
    }
    if (total_used == 0) {
        return allow_empty ? 0 : -1;
    }

    int left = 1;
    for (unsigned b = 1; b <= GZS_MAX_BITS; b++) {
        left <<= 1;
        left -= (int)t->counts[b];
        if (left < 0) return -1; /* oversubscribed */
    }
    if (left > 0 && !(total_used == 1 && t->counts[1] == 1)) {
        if (!allow_empty) return -1; /* incomplete literal tree */
    }

    uint16_t offsets[GZS_MAX_BITS + 1];
    uint32_t code = 0;
    uint16_t sym_off = 0;
    for (unsigned b = 1; b <= GZS_MAX_BITS; b++) {
        code <<= 1;
        t->first_code[b] = code;
        t->first_sym[b] = sym_off;
        offsets[b] = sym_off;
        code += t->counts[b];
        sym_off = (uint16_t)(sym_off + t->counts[b]);
    }

    for (unsigned i = 0; i < nsyms; i++) {
        unsigned l = lens[i];
        if (l > 0) {
            t->syms[offsets[l]++] = (uint16_t)i;
        }
    }

    /* Populate 9-bit fast reverse-bit lookup table */
    for (unsigned b = 1; b <= GZS_FAST_BITS && b <= t->max_len; b++) {
        uint32_t c = t->first_code[b];
        uint16_t idx = t->first_sym[b];
        for (unsigned k = 0; k < t->counts[b]; k++) {
            uint16_t sym = t->syms[idx + k];
            uint32_t rev = reverse_bits(c + k, b);
            uint16_t val = (uint16_t)((sym << 4) | b);
            uint32_t step = 1U << b;
            for (uint32_t fill = rev; fill < GZS_FAST_SIZE; fill += step) {
                t->fast[fill] = val;
            }
        }
    }
    return 0;
}

static inline int huff_decode(farc_gz_stream *gs, const huff_tab *t) {
    if (gs->bitcnt < GZS_MAX_BITS) bit_fill(gs, GZS_MAX_BITS);
    if (gs->bitcnt == 0) return -1;

    uint16_t f = t->fast[gs->bitbuf & GZS_FAST_MASK];
    if (f != 0) {
        unsigned len = f & 0x0FU;
        if (len <= gs->bitcnt) {
            gs->bitbuf >>= len;
            gs->bitcnt -= len;
            return (int)(f >> 4);
        }
    }

    /* Slow canonical decode for codes > 9 bits */
    uint32_t code = 0;
    for (unsigned b = 1; b <= t->max_len; b++) {
        if (gs->bitcnt == 0) {
            bit_fill(gs, 1);
            if (gs->bitcnt == 0) return -1;
        }
        code = (code << 1) | (uint32_t)(gs->bitbuf & 1ULL);
        gs->bitbuf >>= 1;
        gs->bitcnt--;
        if (t->counts[b] > 0) {
            uint32_t diff = code - t->first_code[b];
            if (diff < (uint32_t)t->counts[b]) {
                return (int)t->syms[t->first_sym[b] + diff];
            }
        }
    }
    return -1;
}

static int parse_gzip_header(farc_gz_stream *gs) {
    uint8_t hdr[10];
    if (!read_aligned_bytes(gs, hdr, 10)) {
        farc_set_error("truncated gzip header");
        return -1;
    }
    if (hdr[0] != 0x1F || hdr[1] != 0x8B || hdr[2] != 0x08 || (hdr[3] & 0xE0U) != 0) {
        farc_set_error("not a valid gzip stream");
        return -1;
    }
    uint8_t flg = hdr[3];
    if (flg & 0x04U) { /* FEXTRA */
        uint8_t xl[2];
        if (!read_aligned_bytes(gs, xl, 2)) { farc_set_error("truncated gzip FEXTRA"); return -1; }
        uint16_t xlen = farc_rd16(xl);
        uint8_t skip[256];
        while (xlen > 0) {
            size_t t = FARC_MIN((size_t)xlen, sizeof(skip));
            if (!read_aligned_bytes(gs, skip, t)) { farc_set_error("truncated gzip FEXTRA payload"); return -1; }
            xlen = (uint16_t)(xlen - t);
        }
    }
    if (flg & 0x08U) { /* FNAME */
        uint8_t b = 1;
        while (b != 0) {
            if (!read_aligned_byte(gs, &b)) { farc_set_error("truncated gzip FNAME"); return -1; }
        }
    }
    if (flg & 0x10U) { /* FCOMMENT */
        uint8_t b = 1;
        while (b != 0) {
            if (!read_aligned_byte(gs, &b)) { farc_set_error("truncated gzip FCOMMENT"); return -1; }
        }
    }
    if (flg & 0x02U) { /* FHCRC */
        uint8_t hcrc[2];
        if (!read_aligned_bytes(gs, hcrc, 2)) { farc_set_error("truncated gzip FHCRC"); return -1; }
    }
    gs->member_out = 0;
    gs->member_crc = 0;
    gs->has_members = true;
    return 0;
}

static int setup_fixed_huff(farc_gz_stream *gs) {
    uint8_t ll[288], dl[32];
    for (int i = 0; i <= 143; i++) ll[i] = 8;
    for (int i = 144; i <= 255; i++) ll[i] = 9;
    for (int i = 256; i <= 279; i++) ll[i] = 7;
    for (int i = 280; i <= 287; i++) ll[i] = 8;
    for (int i = 0; i < 32; i++) dl[i] = 5;
    if (huff_build(&gs->lit_tab, ll, 288, false) != 0) return -1;
    if (huff_build(&gs->dist_tab, dl, 32, true) != 0) return -1;
    return 0;
}

static int setup_dynamic_huff(farc_gz_stream *gs) {
    uint32_t hlit = 0, hdist = 0, hclen = 0;
    if (!read_bits(gs, 5, &hlit) || !read_bits(gs, 5, &hdist) || !read_bits(gs, 4, &hclen)) {
        farc_set_error("truncated dynamic deflate header");
        return -1;
    }
    hlit += 257;
    hdist += 1;
    hclen += 4;
    if (hlit > 286 || hdist > 30) {
        farc_set_error("invalid dynamic deflate table sizes");
        return -1;
    }

    uint8_t clen[19];
    memset(clen, 0, sizeof(clen));
    for (uint32_t i = 0; i < hclen; i++) {
        uint32_t v = 0;
        if (!read_bits(gs, 3, &v)) { farc_set_error("truncated code-length table"); return -1; }
        clen[CLEN_ORDER[i]] = (uint8_t)v;
    }
    huff_tab ctab;
    if (huff_build(&ctab, clen, 19, false) != 0) {
        farc_set_error("invalid code-length Huffman tree");
        return -1;
    }

    uint8_t lens[286 + 30];
    uint32_t total = hlit + hdist;
    uint32_t idx = 0;
    while (idx < total) {
        int sym = huff_decode(gs, &ctab);
        if (sym < 0) { farc_set_error("corrupt dynamic Huffman code lengths"); return -1; }
        if (sym < 16) {
            lens[idx++] = (uint8_t)sym;
        } else {
            uint8_t rep_val = 0;
            uint32_t rep_cnt = 0;
            if (sym == 16) {
                if (idx == 0 || !read_bits(gs, 2, &rep_cnt)) {
                    farc_set_error("corrupt Huffman repeat-16");
                    return -1;
                }
                rep_val = lens[idx - 1];
                rep_cnt += 3;
            } else if (sym == 17) {
                if (!read_bits(gs, 3, &rep_cnt)) { farc_set_error("corrupt Huffman repeat-17"); return -1; }
                rep_cnt += 3;
            } else if (sym == 18) {
                if (!read_bits(gs, 7, &rep_cnt)) { farc_set_error("corrupt Huffman repeat-18"); return -1; }
                rep_cnt += 11;
            } else {
                farc_set_error("invalid Huffman code-length symbol");
                return -1;
            }
            if (idx + rep_cnt > total) {
                farc_set_error("Huffman code lengths overflow");
                return -1;
            }
            memset(lens + idx, rep_val, rep_cnt);
            idx += rep_cnt;
        }
    }
    if (lens[256] == 0) {
        farc_set_error("deflate block missing end-of-block symbol");
        return -1;
    }
    if (huff_build(&gs->lit_tab, lens, hlit, false) != 0 ||
        huff_build(&gs->dist_tab, lens + hlit, hdist, true) != 0) {
        farc_set_error("invalid dynamic deflate Huffman tree");
        return -1;
    }
    return 0;
}

static inline uint32_t win_avail(const farc_gz_stream *gs) {
    return (gs->wpos - gs->rpos) & GZS_WIN_MASK;
}

static size_t drain_window(farc_gz_stream *gs, uint8_t *dst, size_t cap) {
    uint32_t avail = win_avail(gs);
    if (avail == 0 || cap == 0) return 0;
    size_t take = FARC_MIN((size_t)avail, cap);
    size_t first = FARC_MIN(take, (size_t)(GZS_WIN_SIZE - gs->rpos));
    memcpy(dst, gs->win + gs->rpos, first);
    gs->member_crc = libdeflate_crc32(gs->member_crc, dst, first);
    if (take > first) {
        size_t second = take - first;
        memcpy(dst + first, gs->win, second);
        gs->member_crc = libdeflate_crc32(gs->member_crc, dst + first, second);
    }
    gs->rpos = (gs->rpos + (uint32_t)take) & GZS_WIN_MASK;
    return take;
}

static void flush_crc_remaining(farc_gz_stream *gs) {
    /* Only called if trailer is checked while window is empty (always drained first) */
    (void)gs;
}

farc_gz_stream *farc_gz_stream_open(HANDLE hin, const uint8_t *mmap_base, uint64_t mmap_size) {
    farc_gz_stream *gs = (farc_gz_stream *)calloc(1, sizeof(farc_gz_stream));
    if (!gs) return NULL;
    gs->hin = hin;
    gs->mmap_base = mmap_base;
    gs->mmap_size = mmap_size;
    if (!mmap_base) {
        gs->in_buf = (uint8_t *)malloc(GZS_IN_CAP);
        if (!gs->in_buf) { free(gs); return NULL; }
    }
    gs->state = ST_GZ_HDR;
    return gs;
}

void farc_gz_stream_close(farc_gz_stream *gs) {
    if (!gs) return;
    free(gs->in_buf);
    free(gs);
}

int farc_gz_stream_read(farc_gz_stream *gs, uint8_t *dst, size_t cap, size_t *out_got) {
    *out_got = 0;
    if (!gs || gs->state == ST_ERR) return -1;
    if (cap == 0) return 0;

    size_t produced = 0;
    while (produced < cap) {
        if (win_avail(gs) > 0) {
            produced += drain_window(gs, dst + produced, cap - produced);
            if (produced >= cap) break;
        }
        if (gs->state == ST_EOF) break;

        if (gs->state == ST_GZ_HDR) {
            if (gs->has_members && !has_more_input(gs)) {
                gs->state = ST_EOF;
                break;
            }
            if (parse_gzip_header(gs) != 0) {
                gs->state = ST_ERR;
                return -1;
            }
            gs->state = ST_BLOCK_HDR;
        } else if (gs->state == ST_BLOCK_HDR) {
            uint32_t bf = 0, bt = 0;
            if (!read_bits(gs, 1, &bf) || !read_bits(gs, 2, &bt)) {
                farc_set_error("truncated deflate block header");
                gs->state = ST_ERR;
                return -1;
            }
            gs->bfinal = (bf != 0);
            if (bt == 0) {
                align_byte(gs);
                uint8_t ln[4];
                if (!read_aligned_bytes(gs, ln, 4)) {
                    farc_set_error("truncated stored deflate block");
                    gs->state = ST_ERR;
                    return -1;
                }
                uint16_t len = farc_rd16(ln);
                uint16_t nlen = farc_rd16(ln + 2);
                if ((uint16_t)(len ^ nlen) != 0xFFFFU) {
                    farc_set_error("corrupt stored deflate block length");
                    gs->state = ST_ERR;
                    return -1;
                }
                gs->stored_rem = len;
                gs->state = (len == 0) ? (gs->bfinal ? ST_GZ_TRAILER : ST_BLOCK_HDR) : ST_STORED;
            } else if (bt == 1) {
                if (setup_fixed_huff(gs) != 0) { gs->state = ST_ERR; return -1; }
                gs->state = ST_HUFF;
            } else if (bt == 2) {
                if (setup_dynamic_huff(gs) != 0) { gs->state = ST_ERR; return -1; }
                gs->state = ST_HUFF;
            } else {
                farc_set_error("invalid deflate block type 3");
                gs->state = ST_ERR;
                return -1;
            }
        } else if (gs->state == ST_STORED) {
            uint32_t space = 32768U - win_avail(gs);
            uint32_t to_read = FARC_MIN(gs->stored_rem, space);
            uint32_t first = FARC_MIN(to_read, GZS_WIN_SIZE - gs->wpos);
            if (!read_aligned_bytes(gs, gs->win + gs->wpos, first)) {
                farc_set_error("truncated stored deflate payload");
                gs->state = ST_ERR;
                return -1;
            }
            if (to_read > first) {
                if (!read_aligned_bytes(gs, gs->win, to_read - first)) {
                    farc_set_error("truncated stored deflate payload");
                    gs->state = ST_ERR;
                    return -1;
                }
            }
            gs->wpos = (gs->wpos + to_read) & GZS_WIN_MASK;
            gs->member_out += to_read;
            gs->stored_rem -= to_read;
            if (gs->stored_rem == 0) {
                gs->state = gs->bfinal ? ST_GZ_TRAILER : ST_BLOCK_HDR;
            }
        } else if (gs->state == ST_HUFF) {
            /* Decode up to 32 KB before draining (guarantees unread window safety) */
            while (win_avail(gs) < 32768U) {
                int sym = huff_decode(gs, &gs->lit_tab);
                if (sym < 0) {
                    farc_set_error("corrupt deflate literal/length symbol");
                    gs->state = ST_ERR;
                    return -1;
                }
                if (sym < 256) {
                    gs->win[gs->wpos] = (uint8_t)sym;
                    gs->wpos = (gs->wpos + 1U) & GZS_WIN_MASK;
                    gs->member_out++;
                } else if (sym == 256) {
                    gs->state = gs->bfinal ? ST_GZ_TRAILER : ST_BLOCK_HDR;
                    break;
                } else {
                    if (sym > 285) {
                        farc_set_error("invalid deflate length code");
                        gs->state = ST_ERR;
                        return -1;
                    }
                    unsigned li = (unsigned)(sym - 257);
                    uint32_t extra = 0;
                    if (LEN_EXTRA[li] > 0 && !read_bits(gs, LEN_EXTRA[li], &extra)) {
                        farc_set_error("truncated deflate length extra bits");
                        gs->state = ST_ERR;
                        return -1;
                    }
                    uint32_t mlen = LEN_BASE[li] + extra;

                    int dsym = huff_decode(gs, &gs->dist_tab);
                    if (dsym < 0 || dsym > 29) {
                        farc_set_error("invalid deflate distance symbol");
                        gs->state = ST_ERR;
                        return -1;
                    }
                    uint32_t dextra = 0;
                    if (DIST_EXTRA[dsym] > 0 && !read_bits(gs, DIST_EXTRA[dsym], &dextra)) {
                        farc_set_error("truncated deflate distance extra bits");
                        gs->state = ST_ERR;
                        return -1;
                    }
                    uint32_t dist = DIST_BASE[dsym] + dextra;
                    if ((uint64_t)dist > gs->member_out) {
                        farc_set_error("deflate distance exceeds decoded history");
                        gs->state = ST_ERR;
                        return -1;
                    }

                    uint32_t src = (gs->wpos - dist) & GZS_WIN_MASK;
                    if (dist >= mlen && src + mlen <= GZS_WIN_SIZE && gs->wpos + mlen <= GZS_WIN_SIZE) {
                        memcpy(gs->win + gs->wpos, gs->win + src, mlen);
                        gs->wpos = (gs->wpos + mlen) & GZS_WIN_MASK;
                    } else {
                        uint32_t wp = gs->wpos;
                        uint32_t sp = src;
                        for (uint32_t k = 0; k < mlen; k++) {
                            gs->win[wp] = gs->win[sp];
                            wp = (wp + 1U) & GZS_WIN_MASK;
                            sp = (sp + 1U) & GZS_WIN_MASK;
                        }
                        gs->wpos = wp;
                    }
                    gs->member_out += mlen;
                }
            }
        } else if (gs->state == ST_GZ_TRAILER) {
            /* Window must already be drained so member_crc covers all emitted bytes! */
            if (win_avail(gs) > 0) continue;
            flush_crc_remaining(gs);
            align_byte(gs);
            uint8_t tr[8];
            if (!read_aligned_bytes(gs, tr, 8)) {
                farc_set_error("truncated gzip trailer");
                gs->state = ST_ERR;
                return -1;
            }
            uint32_t exp_crc = farc_rd32(tr);
            uint32_t exp_isize = farc_rd32(tr + 4);
            if (gs->member_crc != exp_crc) {
                farc_set_error("gzip CRC32 mismatch (got %08X, expected %08X)", gs->member_crc, exp_crc);
                gs->state = ST_ERR;
                return -1;
            }
            if ((uint32_t)(gs->member_out & 0xFFFFFFFFULL) != exp_isize) {
                farc_set_error("gzip ISIZE mismatch");
                gs->state = ST_ERR;
                return -1;
            }
            gs->state = ST_GZ_HDR; /* check for another concatenated gzip member */
        }
    }

    *out_got = produced;
    return produced > 0 ? 1 : 0;
}
