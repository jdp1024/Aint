/* AINT - (A)IN (I)s (N)ow (T)hreaded
 * by jdp1024
 * Distributed under GPLv3
 */

#ifndef LIBAIN_H
#define LIBAIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(LIBAIN_SHARED)
#if defined(LIBAIN_BUILD)
#define LIBAIN_API __declspec(dllexport)
#else
#define LIBAIN_API __declspec(dllimport)
#endif
#elif defined(LIBAIN_SHARED) && defined(__GNUC__)
#define LIBAIN_API __attribute__((visibility("default")))
#else
#define LIBAIN_API
#endif

typedef enum {
    LIBAIN_OK = 0,
    LIBAIN_NEED_INPUT = 1,
    LIBAIN_NEED_OUTPUT = 2,
    LIBAIN_STREAM_END = 3,
    LIBAIN_INVALID_ARGUMENT = -1,
    LIBAIN_OUTPUT_TOO_SMALL = -2,
    LIBAIN_CODEC_ERROR = -3,
    LIBAIN_INVALID_DATA = -4,
    LIBAIN_TRUNCATED = -5,
    LIBAIN_LIMIT_EXCEEDED = -6,
    LIBAIN_OUT_OF_MEMORY = -7,
    LIBAIN_IO_ERROR = -8,
    LIBAIN_UNSUPPORTED = -9,
    LIBAIN_PASSWORD_REQUIRED = -10,
    LIBAIN_INCORRECT_PASSWORD = -11,
    LIBAIN_CHECKSUM_ERROR = -12
} libain_status;

/* Upper bound for the encoded size of a block of src_size bytes, for all
 * supported levels and inputs. This is conservative, not the exact size.
 * Returns INVALID_ARGUMENT for src_size > INT_MAX or a NULL bound. */
LIBAIN_API libain_status libain_compress_bound(size_t src_size, size_t *bound);

/* Compress one independent raw AIN stream. level is 1, 2, 3, 8, or 9.
 * src and dst may be NULL only if their respective sizes are zero.
 * *written receives the encoded size on success or OUTPUT_TOO_SMALL.
 * No destination bytes are modified when the output buffer is too small.
 * Input larger than INT_MAX is not supported by this block API. Use
 * libain_compress_bound to size a destination before compressing once. */
LIBAIN_API libain_status libain_compress_block(
    const void *src, size_t src_size, void *dst, size_t dst_capacity,
    size_t *written, int level);

typedef struct libain_encoder libain_encoder;

/* threads: 1 = serial, 2..256 = worker count, 0 = automatic. Encoder
 * memory is bounded by the fixed block size and worker count. */
LIBAIN_API libain_encoder *libain_encoder_create(int level, unsigned threads);
LIBAIN_API libain_status libain_encoder_reset(libain_encoder *encoder);
LIBAIN_API void libain_encoder_free(libain_encoder *encoder);

/* Counts, final, buffer lifetime and concurrency follow decoder_process.
 * After the final call starts, each subsequent call must pass the entire
 * unconsumed portion of that final input and set final again. */
LIBAIN_API libain_status libain_encoder_process(
    libain_encoder *encoder, const void *src, size_t *src_size,
    void *dst, size_t *dst_size, int final);

/* Validate one complete stream without materializing its output. Trailing
 * bytes are allowed and excluded from *consumed. output_limit is the maximum
 * decoded size (use SIZE_MAX for no smaller limit). On error, both outputs
 * are zero. Validation is structural; raw streams have no checksum. */
LIBAIN_API libain_status libain_validate_block(
    const void *src, size_t src_size, size_t output_limit,
    size_t *consumed, size_t *decoded_size);

/* Decompress one complete stream. Input and output must not overlap. Trailing
 * bytes are allowed and excluded from *consumed. On OUTPUT_TOO_SMALL, *written
 * is the required size, *consumed is zero, and dst is unchanged. On other
 * errors both outputs are zero and dst is unchanged. */
LIBAIN_API libain_status libain_decompress_block(
    const void *src, size_t src_size, void *dst, size_t dst_capacity,
    size_t *consumed, size_t *written);

typedef struct libain_decoder libain_decoder;

/* A decoder owns a fixed-size history and retains no caller buffers. */
LIBAIN_API libain_decoder *libain_decoder_create(size_t output_limit);
LIBAIN_API libain_status libain_decoder_reset(libain_decoder *decoder,
                                              size_t output_limit);
LIBAIN_API void libain_decoder_free(libain_decoder *decoder);

/* *src_size and *dst_size are capacities on entry and consumed/produced
 * counts on return. Buffers must not overlap. final means no input exists
 * beyond the supplied bytes; pass it again if an output-full return requires
 * a subsequent call. Output is provisional until STREAM_END. A truncated,
 * invalid or limit-exceeded decoder must be reset before reuse. Calls on
 * the same decoder must not overlap. */
LIBAIN_API libain_status libain_decoder_process(
    libain_decoder *decoder, const void *src, size_t *src_size,
    void *dst, size_t *dst_size, int final);

typedef struct libain_archive libain_archive;

typedef struct {
    const char *name;       /* owned by archive; valid until close */
    uint32_t size;
    uint32_t dos_timestamp;
    uint8_t attributes;
} libain_member_info;

typedef struct {
    const char *name;
    const void *data;
    size_t size;
    uint32_t dos_timestamp;
    uint8_t attributes;
} libain_archive_entry;

/* Create or rewrite a single-volume archive from caller-owned entries.
 * method is 1, 2, 3, 4 (stored), 8 or 9; threads is 0..256 as for the
 * streaming encoder. With overwrite=0, an existing path is never replaced.
 * With overwrite=1, writing is not transactional: an I/O failure may leave
 * an incomplete file. The caller must supply a separate destination if the
 * original archive must be preserved. */
LIBAIN_API libain_status libain_archive_write(
    const char *path, const libain_archive_entry *entries, size_t count,
    int method, const char *password, unsigned threads, int overwrite);

/* Write indexed volumes, starting at an .AIN path followed by .001, etc.
 * volume_size is the maximum bytes per volume; count must be nonzero.
 * With overwrite=0 each path is exclusively created. Writes are not
 * transactional: failure can leave partial new or overwritten volumes. */
LIBAIN_API libain_status libain_archive_write_volumes(
    const char *path, const libain_archive_entry *entries, size_t count,
    int method, const char *password, unsigned threads, int overwrite,
    size_t volume_size);

/* Open a single-volume or multi-volume archive. For indexed and original
 * stream volumes pass the first .AIN path; AINT raw slices may also start
 * with .001. Limits apply to the sum of volume file sizes, the sum of
 * decoded index sizes, and each decoded span and reconstructed member.
 * SIZE_MAX means no smaller limit. A NULL password permits listing a
 * garbled archive, but not reading it. Missing volumes return IO_ERROR. */
LIBAIN_API libain_status libain_archive_open(
    const char *path, const char *password, size_t max_file_size,
    size_t max_index_size, size_t max_span_size, libain_archive **archive);
LIBAIN_API void libain_archive_close(libain_archive *archive);
LIBAIN_API libain_status libain_archive_member_count(
    const libain_archive *archive, size_t *count);
LIBAIN_API libain_status libain_archive_member(
    const libain_archive *archive, size_t index, libain_member_info *info);
LIBAIN_API libain_status libain_archive_verify(const libain_archive *archive);
/* Verify the containing span and copy one member to dst. On OUTPUT_TOO_SMALL,
 * *written is the required size and dst is unchanged. Names are metadata,
 * not paths to be used for extraction without a caller-defined safety policy. */
LIBAIN_API libain_status libain_archive_read(
    const libain_archive *archive, size_t index, void *dst,
    size_t dst_capacity, size_t *written);

typedef struct libain_archive_editor libain_archive_editor;
/* Create an in-memory editor, optionally populated from a verified archive.
 * max_total_size limits the sum of member sizes; copying and compression
 * require additional memory. Changes remain private until write is called. */
LIBAIN_API libain_status libain_archive_editor_create(
    libain_archive *source, size_t max_total_size,
    libain_archive_editor **editor);
LIBAIN_API void libain_archive_editor_free(libain_archive_editor *editor);
LIBAIN_API libain_status libain_archive_editor_count(
    const libain_archive_editor *editor, size_t *count);
LIBAIN_API libain_status libain_archive_editor_add(
    libain_archive_editor *editor, const libain_archive_entry *entry);
LIBAIN_API libain_status libain_archive_editor_replace(
    libain_archive_editor *editor, size_t index,
    const libain_archive_entry *entry);
LIBAIN_API libain_status libain_archive_editor_remove(
    libain_archive_editor *editor, size_t index);
/* Same single-volume and overwrite semantics as libain_archive_write. */
LIBAIN_API libain_status libain_archive_editor_write(
    const libain_archive_editor *editor, const char *path, int method,
    const char *password, unsigned threads, int overwrite);
LIBAIN_API libain_status libain_archive_editor_write_volumes(
    const libain_archive_editor *editor, const char *path, int method,
    const char *password, unsigned threads, int overwrite, size_t volume_size);

#ifdef __cplusplus
}
#endif
#endif
