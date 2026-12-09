#ifndef FARC_TARZST_ENGINE_H
#define FARC_TARZST_ENGINE_H

#include "common.h"

int farc_tarzst_create(const char *archive_path, const farc_file_list *files, const farc_opts *opts);
int farc_tarzst_extract(const char *archive_path, const char *out_dir, const farc_opts *opts, bool test_only);
int farc_tarzst_list(const char *archive_path, const farc_opts *opts);
int farc_tarzst_cat(const char *archive_path, const char *entry_path, const farc_opts *opts);
int farc_tarzst_grep(const char *archive_path, const char *pattern, const farc_opts *opts);

int farc_zst_compress_file(const char *archive_path, const char *input_path, const farc_opts *opts);
int farc_zst_decompress_file(const char *archive_path, const char *out_dir, const farc_opts *opts, bool test_only);
int farc_zst_cat_file(const char *archive_path, const farc_opts *opts);
int farc_zst_grep_file(const char *archive_path, const char *pattern, const farc_opts *opts);

#endif /* FARC_TARZST_ENGINE_H */
