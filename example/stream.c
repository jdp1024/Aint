/* AINT - (A)IN (I)s (N)ow (T)hreaded
 * by jdp1024
 * Distributed under GPLv3
 */

 #define _CRT_SECURE_NO_WARNINGS 1
#include "libain.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void generate_input(unsigned char *input, size_t size)
{
    unsigned char pattern[256];
    size_t i, j;
    for (i = 0; i < size; i++) {
        if (i % 65536 == 0)
            for (j = 0; j < sizeof pattern; j++)
                pattern[j] = (unsigned char)(rand() % 256);
        input[i] = i % 16 == 0 ? (unsigned char)(rand() % 256)
                               : pattern[i % sizeof pattern];
    }
}

int main(void)
{
    const size_t input_size = 10u * 1024u * 1024u;
    unsigned char *input = NULL;
    unsigned char compressed_input[65536], output[16384];
    FILE *compressed = NULL;
    libain_encoder *encoder = NULL;
    libain_decoder *decoder = NULL;
    libain_status status;
    size_t input_pos = 0, compressed_size = 0, decoded_size = 0;
    size_t read_size = 0, consumed_size = 0, buffer_pos = 0, buffer_size = 0;
    time_t seed = time(NULL);
    int result = 1;

    if (seed == (time_t)-1) {
        fprintf(stderr, "Unable to obtain random seed\n");
        goto cleanup;
    }
    srand((unsigned)seed);
    input = (unsigned char *)malloc(input_size);
    if (!input) {
        fprintf(stderr, "Unable to allocate input buffer\n");
        goto cleanup;
    }
    generate_input(input, input_size);
    compressed = tmpfile();
    if (!compressed) {
        fprintf(stderr, "Unable to create temporary compressed file\n");
        goto cleanup;
    }
    encoder = libain_encoder_create(2, 1);
    if (!encoder) {
        fprintf(stderr, "Unable to create encoder\n");
        goto cleanup;
    }
    do {
        size_t in = input_size - input_pos;
        size_t out = sizeof output;
        if (in > 65536) in = 65536;
        status = libain_encoder_process(encoder, input + input_pos, &in,
            output, &out, input_pos + in == input_size);
        input_pos += in;
        if (status != LIBAIN_STREAM_END && status != LIBAIN_NEED_INPUT &&
            status != LIBAIN_NEED_OUTPUT) {
            fprintf(stderr, "Compression failed: %d\n", status);
            goto cleanup;
        }
        if (!in && !out && status != LIBAIN_STREAM_END) {
            fprintf(stderr, "Encoder made no progress\n");
            goto cleanup;
        }
        if (fwrite(output, 1, out, compressed) != out) {
            fprintf(stderr, "Unable to write compressed data\n");
            goto cleanup;
        }
        compressed_size += out;
    } while (status != LIBAIN_STREAM_END);
    libain_encoder_free(encoder);
    encoder = NULL;
    if (input_pos != input_size) {
        fprintf(stderr, "Encoder did not consume all input\n");
        goto cleanup;
    }
    if (fseek(compressed, 0, SEEK_SET)) {
        fprintf(stderr, "Unable to rewind compressed data\n");
        goto cleanup;
    }
    decoder = libain_decoder_create(input_size);
    if (!decoder) {
        fprintf(stderr, "Unable to create decoder\n");
        goto cleanup;
    }
    do {
        size_t in, out = sizeof output;
        if (buffer_pos == buffer_size && read_size < compressed_size) {
            size_t remaining = compressed_size - read_size;
            buffer_size = remaining < sizeof compressed_input
                        ? remaining : sizeof compressed_input;
            if (fread(compressed_input, 1, buffer_size, compressed) != buffer_size) {
                fprintf(stderr, "Unable to read compressed data\n");
                goto cleanup;
            }
            read_size += buffer_size;
            buffer_pos = 0;
        }
        in = buffer_size - buffer_pos;
        status = libain_decoder_process(decoder, compressed_input + buffer_pos,
            &in, output, &out, read_size == compressed_size);
        buffer_pos += in;
        consumed_size += in;
        if (status != LIBAIN_STREAM_END && status != LIBAIN_NEED_INPUT &&
            status != LIBAIN_NEED_OUTPUT) {
            fprintf(stderr, "Decompression failed: %d\n", status);
            goto cleanup;
        }
        if (!in && !out && status != LIBAIN_STREAM_END) {
            fprintf(stderr, "Decoder made no progress\n");
            goto cleanup;
        }
        if (out > input_size - decoded_size ||
            memcmp(output, input + decoded_size, out)) {
            fprintf(stderr, "Decoded data does not match the input\n");
            goto cleanup;
        }
        decoded_size += out;
    } while (status != LIBAIN_STREAM_END);
    if (decoded_size != input_size || consumed_size != compressed_size) {
        fprintf(stderr, "Stream sizes do not match\n");
        goto cleanup;
    }
    printf("%zu bytes streamed to %zu bytes (%.2f%%) and back; seed %u\n",
           input_size, compressed_size, 100.0 * compressed_size / input_size,
           (unsigned)seed);
    result = 0;

cleanup:
    libain_encoder_free(encoder);
    libain_decoder_free(decoder);
    if (compressed && fclose(compressed)) {
        fprintf(stderr, "Unable to close temporary compressed file\n");
        result = 1;
    }
    free(input);
    return result;
}
