/* AINT - (A)IN (I)s (N)ow (T)hreaded
 * by jdp1024
 * Distributed under GPLv3
 */

#include "libain.h"
#include "ain.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

struct libain_decoder {
    AinDecS *decoder;
    libain_status failed;
};

struct libain_encoder {
    AinBuf pending;
    AinEncS *encoder;
    size_t offset, final_remaining;
    int level, final_started, finished, failed;
    unsigned threads;
};

static int valid_level(int level)
{
    return level == 1 || level == 2 || level == 3 || level == 8 || level == 9;
}

libain_encoder *libain_encoder_create(int level, unsigned threads)
{
    libain_encoder *e;
    if (!valid_level(level) || threads > 256)
        return NULL;
    e = (libain_encoder *)calloc(1, sizeof *e);
    if (!e)
        return NULL;
    ain_buf_init(&e->pending);
    e->encoder = ain_enc_open_mt(&e->pending, level, 65536, threads);
    if (!e->encoder) {
        free(e);
        return NULL;
    }
    e->level = level;
    e->threads = threads;
    return e;
}

libain_status libain_encoder_reset(libain_encoder *e)
{
    AinEncS *next;
    if (!e)
        return LIBAIN_INVALID_ARGUMENT;
    next = ain_enc_open_mt(&e->pending, e->level, 65536, e->threads);
    if (!next)
        return LIBAIN_CODEC_ERROR;
    ain_enc_free(e->encoder);
    e->encoder = next;
    e->pending.len = 0;
    e->offset = e->final_remaining = 0;
    e->final_started = e->finished = e->failed = 0;
    return LIBAIN_OK;
}

void libain_encoder_free(libain_encoder *e)
{
    if (e) {
        ain_enc_free(e->encoder);
        ain_buf_free(&e->pending);
        free(e);
    }
}

libain_status libain_encoder_process(libain_encoder *e, const void *src,
                                     size_t *src_size, void *dst,
                                     size_t *dst_size, int final)
{
    const uint8_t *input = (const uint8_t *)src;
    uint8_t *output = (uint8_t *)dst;
    size_t si = 0, di = 0, sn, dn, take;
    libain_status result;
    if (!e || !src_size || !dst_size || src_size == dst_size ||
        (!src && *src_size) || (!dst && *dst_size) ||
        (final != 0 && final != 1))
        return LIBAIN_INVALID_ARGUMENT;
    sn = *src_size;
    dn = *dst_size;
    if (e->failed) {
        *src_size = *dst_size = 0;
        return LIBAIN_CODEC_ERROR;
    }
    if (e->final_started && (!final || sn != e->final_remaining))
        return LIBAIN_INVALID_ARGUMENT;
    if (final && !e->final_started) {
        e->final_started = 1;
        e->final_remaining = sn;
    }
    for (;;) {
        if (e->offset < e->pending.len) {
            take = e->pending.len - e->offset;
            if (take > dn - di) take = dn - di;
            if (take) {
                memcpy(output + di, e->pending.p + e->offset, take);
                di += take;
                e->offset += take;
            }
            if (e->offset < e->pending.len) {
                result = LIBAIN_NEED_OUTPUT;
                break;
            }
            e->pending.len = e->offset = 0;
        }
        if (e->finished) {
            result = LIBAIN_STREAM_END;
            break;
        }
        if (si < sn) {
            take = sn - si;
            if (take > 65536) take = 65536;
            if (ain_enc_feed(e->encoder, input + si, take)) {
                e->failed = 1;
                result = LIBAIN_CODEC_ERROR;
                break;
            }
            si += take;
            if (e->final_started) e->final_remaining -= take;
        } else if (e->final_started) {
            if (ain_enc_finish(e->encoder)) {
                e->failed = 1;
                result = LIBAIN_CODEC_ERROR;
                break;
            }
            e->finished = 1;
        } else {
            result = LIBAIN_NEED_INPUT;
            break;
        }
    }
    *src_size = si;
    *dst_size = di;
    return result;
}

static libain_status decode_status(int status, int final)
{
    switch (status) {
    case AIN_DEC_INPUT: return final ? LIBAIN_TRUNCATED : LIBAIN_NEED_INPUT;
    case AIN_DEC_OUTPUT: return LIBAIN_NEED_OUTPUT;
    case AIN_DEC_DONE: return LIBAIN_STREAM_END;
    case AIN_DEC_LIMIT: return LIBAIN_LIMIT_EXCEEDED;
    default: return LIBAIN_INVALID_DATA;
    }
}

libain_decoder *libain_decoder_create(size_t output_limit)
{
    libain_decoder *d = (libain_decoder *)malloc(sizeof *d);
    if (!d)
        return NULL;
    d->decoder = ain_dec_open(output_limit, 0);
    d->failed = LIBAIN_OK;
    if (!d->decoder) {
        free(d);
        return NULL;
    }
    return d;
}

libain_status libain_decoder_reset(libain_decoder *d, size_t output_limit)
{
    AinDecS *next;
    if (!d)
        return LIBAIN_INVALID_ARGUMENT;
    next = ain_dec_open(output_limit, 0);
    if (!next)
        return LIBAIN_OUT_OF_MEMORY;
    ain_dec_free(d->decoder);
    d->decoder = next;
    d->failed = LIBAIN_OK;
    return LIBAIN_OK;
}

void libain_decoder_free(libain_decoder *d)
{
    if (d) {
        ain_dec_free(d->decoder);
        free(d);
    }
}

libain_status libain_decoder_process(libain_decoder *d, const void *src,
                                     size_t *src_size, void *dst,
                                     size_t *dst_size, int final)
{
    libain_status result;
    int rc;
    if (!d || !src_size || !dst_size || src_size == dst_size ||
        (!src && *src_size) || (!dst && *dst_size) ||
        (final != 0 && final != 1))
        return LIBAIN_INVALID_ARGUMENT;
    if (d->failed != LIBAIN_OK) {
        *src_size = *dst_size = 0;
        return d->failed;
    }
    rc = ain_dec_run(d->decoder, (const uint8_t *)src, src_size,
                     (uint8_t *)dst, dst_size);
    result = decode_status(rc, final);
    if (result < 0)
        d->failed = result;
    return result;
}

libain_status libain_validate_block(const void *src, size_t src_size,
                                    size_t output_limit, size_t *consumed,
                                    size_t *decoded_size)
{
    AinDecS *d;
    size_t input = src_size, output = 0;
    int rc;
    libain_status result;
    if (!consumed || !decoded_size || consumed == decoded_size ||
        (!src && src_size))
        return LIBAIN_INVALID_ARGUMENT;
    *consumed = *decoded_size = 0;
    d = ain_dec_open(output_limit, 1);
    if (!d)
        return LIBAIN_OUT_OF_MEMORY;
    rc = ain_dec_run(d, (const uint8_t *)src, &input, NULL, &output);
    result = decode_status(rc, 1);
    if (result == LIBAIN_STREAM_END) {
        *consumed = input;
        *decoded_size = ain_dec_size(d);
        result = LIBAIN_OK;
    }
    ain_dec_free(d);
    return result;
}

libain_status libain_decompress_block(const void *src, size_t src_size,
                                      void *dst, size_t dst_capacity,
                                      size_t *consumed, size_t *written)
{
    libain_status result;
    AinDecS *d;
    size_t input, output, required, stream_size;
    int rc;
    if (!consumed || !written || consumed == written || (!src && src_size) ||
        (!dst && dst_capacity))
        return LIBAIN_INVALID_ARGUMENT;
    *consumed = *written = 0;
    result = libain_validate_block(src, src_size, SIZE_MAX, &stream_size,
                                   &required);
    if (result != LIBAIN_OK)
        return result;
    if (required > dst_capacity) {
        *written = required;
        return LIBAIN_OUTPUT_TOO_SMALL;
    }
    d = ain_dec_open(required, 0);
    if (!d)
        return LIBAIN_OUT_OF_MEMORY;
    input = stream_size;
    output = dst_capacity;
    rc = ain_dec_run(d, (const uint8_t *)src, &input, (uint8_t *)dst, &output);
    ain_dec_free(d);
    if (rc != AIN_DEC_DONE || input != stream_size || output != required)
        return LIBAIN_CODEC_ERROR;
    *consumed = input;
    *written = output;
    return LIBAIN_OK;
}

libain_status libain_compress_bound(size_t src_size, size_t *bound)
{
    /* Each literal costs at most 15 bits; each match costs at most 44
     * bits for at least 3 input bytes. Each tree body costs at most 15
     * bits per symbol (a zero run costs at most 24 bits for >= 3 symbols).
     * Both tree headers cost at most 2*(5 + 19*12 + 9) bits. Include the
     * initial bit and the 30-bit terminator, then round up to bytes. */
    const size_t overhead = 2 * (5 + 19 * 12 + 9) +
                            (AIN_SYMS_A + AIN_SYMS_B) * 15 + 31;
    size_t extra;
    if (!bound || src_size > INT_MAX)
        return LIBAIN_INVALID_ARGUMENT;
    *bound = 0;
    if (src_size / 8 > SIZE_MAX / 7)
        return LIBAIN_LIMIT_EXCEEDED;
    extra = (src_size / 8) * 7 + ((src_size % 8) * 7 + overhead + 7) / 8;
    if (extra > SIZE_MAX - src_size)
        return LIBAIN_LIMIT_EXCEEDED;
    *bound = src_size + extra;
    return LIBAIN_OK;
}

libain_status libain_compress_block(const void *src, size_t src_size,
                                   void *dst, size_t dst_capacity,
                                   size_t *written, int level)
{
    static const uint8_t empty = 0;
    AinBuf out;
    int rc;
    if (!written || (!src && src_size) || (!dst && dst_capacity) ||
        src_size > INT_MAX ||
        !valid_level(level))
        return LIBAIN_INVALID_ARGUMENT;
    *written = 0;
    ain_buf_init(&out);
    rc = ain_encode_stream(src_size ? (const uint8_t *)src : &empty,
                           src_size, &out, level);
    if (rc) {
        ain_buf_free(&out);
        return LIBAIN_CODEC_ERROR;
    }
    *written = out.len;
    if (out.len > dst_capacity) {
        ain_buf_free(&out);
        return LIBAIN_OUTPUT_TOO_SMALL;
    }
    if (out.len)
        memcpy(dst, out.p, out.len);
    ain_buf_free(&out);
    return LIBAIN_OK;
}
