/* AINT - (A)IN (I)s (N)ow (T)hreaded
 * by jdp1024
 * Distributed under GPLv3
 */

 #include "libain.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    static const char message[] = "AIN AIN AIN AIN";
    size_t size = 0;
    size_t consumed, decoded_size;
    char decoded[sizeof message - 1];
    unsigned char *encoded;
    libain_status status;

    status = libain_compress_bound(sizeof message - 1, &size);
    if (status != LIBAIN_OK) {
        fprintf(stderr, "Unable to determine compression bound: %d\n", status);
        return 1;
    }
    encoded = (unsigned char *)malloc(size);
    if (!encoded) {
        fprintf(stderr, "Unable to allocate output buffer\n");
        return 1;
    }
    status = libain_compress_block(message, sizeof message - 1, encoded, size,
                                   &size, 2);
    if (status != LIBAIN_OK) {
        fprintf(stderr, "Compression failed: %d\n", status);
        free(encoded);
        return 1;
    }
    status = libain_decompress_block(encoded, size, decoded, sizeof decoded,
                                     &consumed, &decoded_size);
    if (status != LIBAIN_OK || consumed != size ||
        decoded_size != sizeof decoded ||
        memcmp(decoded, message, sizeof decoded)) {
        fprintf(stderr, "Decompression failed: %d\n", status);
        free(encoded);
        return 1;
    }
    printf("%zu bytes compressed to %zu bytes\n", sizeof message - 1, size);
    free(encoded);
    return 0;
}
