#ifndef FARC_GZ_STREAM_H
#define FARC_GZ_STREAM_H

#include "common.h"

/*
 * Streaming RFC 1952 / RFC 1951 Gzip decoder with bounded ~320 KB RAM,
 * multi-member support, hardware-accelerated libdeflate_crc32 verification,
 * and unlimited uncompressed stream size.
 */
typedef struct farc_gz_stream farc_gz_stream;

farc_gz_stream *farc_gz_stream_open(HANDLE hin, const uint8_t *mmap_base, uint64_t mmap_size);
void farc_gz_stream_close(farc_gz_stream *gs);

/*
 * Decode next chunk into caller buffer (up to cap bytes).
 * Returns:
 *   > 0 : bytes written to dst
 *     0 : clean EOF (all gzip members verified: CRC32 + ISIZE)
 *    -1 : corrupt/truncated gzip stream (diagnostic captured via farc_set_error)
 */
int farc_gz_stream_read(farc_gz_stream *gs, uint8_t *dst, size_t cap, size_t *out_got);

#endif /* FARC_GZ_STREAM_H */
