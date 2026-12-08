/* AINT - (A)IN (I)s (N)ow (T)hreaded
 * by jdp1024
 * Distributed under GPLv3
 */
#include "libain.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    static const char message[] = "Hello from libain!\n";
    libain_archive_entry entry;
    libain_archive *archive = NULL;
    libain_member_info info;
    libain_status status;
    char data[sizeof message];
    size_t written;
    if (argc != 2) {
        fprintf(stderr, "Usage: archive-example <new-archive-path>\n");
        return 1;
    }
    memset(&entry, 0, sizeof entry);
    entry.name = "hello.txt";
    entry.data = message;
    entry.size = sizeof message - 1;
    status = libain_archive_write(argv[1], &entry, 1, 2, NULL, 1, 0);
    if (status != LIBAIN_OK) {
        fprintf(stderr, "Archive creation failed: %d\n", status);
        return 1;
    }
    status = libain_archive_open(argv[1], NULL, SIZE_MAX, SIZE_MAX,
                                  SIZE_MAX, &archive);
    if (status == LIBAIN_OK)
        status = libain_archive_verify(archive);
    if (status == LIBAIN_OK)
        status = libain_archive_member(archive, 0, &info);
    if (status == LIBAIN_OK)
        status = libain_archive_read(archive, 0, data, sizeof data, &written);
    if (status != LIBAIN_OK) {
        fprintf(stderr, "Archive read failed: %d\n", status);
        libain_archive_close(archive);
        return 1;
    }
    printf("%s (%zu bytes):\n", info.name, written);
    if (fwrite(data, 1, written, stdout) != written) {
        libain_archive_close(archive);
        return 1;
    }
    libain_archive_close(archive);
    return 0;
}
