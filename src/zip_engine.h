#ifndef FARC_ZIP_ENGINE_H
#define FARC_ZIP_ENGINE_H

#include "common.h"

int farc_zip_create(const char *archive_path, const farc_file_list *files, const farc_opts *opts);
int farc_zip_extract(const char *archive_path, const char *out_dir, const farc_opts *opts, bool test_only);
int farc_zip_list(const char *archive_path, const farc_opts *opts);
int farc_zip_cat(const char *archive_path, const char *entry_path, const farc_opts *opts);
int farc_zip_grep(const char *archive_path, const char *pattern, const farc_opts *opts);

#endif /* FARC_ZIP_ENGINE_H */
