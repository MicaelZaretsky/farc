#ifndef FARC_TARZST_ENGINE_H
#define FARC_TARZST_ENGINE_H

#include "common.h"

typedef enum {
    FARC_TAR_ZSTD = 0,
    FARC_TAR_GZIP,
    FARC_TAR_RAW
} farc_tar_codec;

int farc_tar_create_ex(const char *archive_path, const farc_file_list *files,
                       const farc_opts *opts, farc_tar_codec codec);
int farc_tar_extract_ex(const char *archive_path, const char *out_dir,
                        const farc_opts *opts, bool test_only, farc_tar_codec codec);
int farc_tar_list_ex(const char *archive_path, const farc_opts *opts, farc_tar_codec codec);
int farc_tar_cat_ex(const char *archive_path, const char *entry_path,
                    const farc_opts *opts, farc_tar_codec codec);
int farc_tar_grep_ex(const char *archive_path, const char *pattern,
                     const farc_opts *opts, farc_tar_codec codec);

/* Backwards-compatible TAR.ZST wrappers (used by fuzz harnesses) */
int farc_tarzst_create(const char *archive_path, const farc_file_list *files, const farc_opts *opts);
int farc_tarzst_extract(const char *archive_path, const char *out_dir, const farc_opts *opts, bool test_only);
int farc_tarzst_list(const char *archive_path, const farc_opts *opts);
int farc_tarzst_cat(const char *archive_path, const char *entry_path, const farc_opts *opts);
int farc_tarzst_grep(const char *archive_path, const char *pattern, const farc_opts *opts);

int farc_zst_compress_file(const char *archive_path, const char *input_path, const farc_opts *opts);
int farc_zst_decompress_file(const char *archive_path, const char *out_dir, const farc_opts *opts, bool test_only);
int farc_zst_cat_file(const char *archive_path, const farc_opts *opts);
int farc_zst_grep_file(const char *archive_path, const char *pattern, const farc_opts *opts);

int farc_gz_compress_file(const char *archive_path, const char *input_path, const farc_opts *opts);
int farc_gz_decompress_file(const char *archive_path, const char *out_dir, const farc_opts *opts, bool test_only);
int farc_gz_cat_file(const char *archive_path, const farc_opts *opts);
int farc_gz_grep_file(const char *archive_path, const char *pattern, const farc_opts *opts);

#endif /* FARC_TARZST_ENGINE_H */
