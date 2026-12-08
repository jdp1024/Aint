/* AINT - (A)IN (I)s (N)ow (T)hreaded
 * by jdp1024
 * Distributed under GPLv3
 */

#define _CRT_SECURE_NO_WARNINGS 1
#include "libain.h"
#include "ain.h"
#include "fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    size_t volume, entry, next;
} ArchiveFragment;

typedef struct {
    libain_member_info info;
    size_t first, last;
    int continued;
} ArchiveMember;

struct libain_archive {
    AinArchive archive;
    size_t max_span_size;
    int volume_part;
    struct libain_archive **volumes;
    size_t volume_count, member_count, fragment_count;
    ArchiveMember *members;
    ArchiveFragment *fragments;
};

struct libain_archive_editor {
    AinEnt *entries;
    int count;
    size_t total, limit;
};

typedef struct {
    size_t first, last, offset, compressed, decoded, member_offset;
    uint16_t checksum;
} ArchiveSpan;

static int archive_entry_valid(const libain_archive_entry *entry)
{
    return entry && entry->name && *entry->name &&
           (entry->data || !entry->size) && strlen(entry->name) < 1024;
}

static libain_status archive_write(const char *path,
                                    const libain_archive_entry *entries,
                                    size_t count, int method,
                                    const char *password, unsigned threads,
                                    int overwrite, size_t volume_size)
{
    AinEnt *input;
    size_t i, total = 0;
    int speed, rc;
    if (!path || !*path || (!entries && count) || threads > 256 ||
        (overwrite != 0 && overwrite != 1) ||
        (method != 1 && method != 2 && method != 3 && method != 4 &&
         method != 8 && method != 9))
        return LIBAIN_INVALID_ARGUMENT;
    if (count > 65535)
        return LIBAIN_LIMIT_EXCEEDED;
    for (i = 0; i < count; i++) {
        if (!archive_entry_valid(&entries[i]))
            return LIBAIN_INVALID_ARGUMENT;
        if (entries[i].size > (size_t)UINT32_MAX - AIN_HDR_SIZE - total)
            return LIBAIN_LIMIT_EXCEEDED;
        total += entries[i].size;
    }
    input = (AinEnt *)calloc(count ? count : 1, sizeof *input);
    if (!input)
        return LIBAIN_OUT_OF_MEMORY;
    for (i = 0; i < count; i++) {
        input[i].name = (char *)entries[i].name;
        input[i].data = (uint8_t *)entries[i].data;
        input[i].n = entries[i].size;
        input[i].ts = entries[i].dos_timestamp;
        input[i].attr = entries[i].attributes;
    }
    speed = method == 4 ? 2 : method;
    rc = ain_write_mt_library(path, method, input, (int)count, volume_size, speed,
                              password, threads, overwrite);
    free(input);
    if (!rc) return LIBAIN_OK;
    if (rc == -2) return LIBAIN_OUT_OF_MEMORY;
    if (rc == -9 || rc == -10) return LIBAIN_IO_ERROR;
    return LIBAIN_CODEC_ERROR;
}

libain_status libain_archive_write(const char *path,
                                    const libain_archive_entry *entries,
                                    size_t count, int method,
                                    const char *password, unsigned threads,
                                    int overwrite)
{
    return archive_write(path, entries, count, method, password, threads,
                         overwrite, 0);
}

libain_status libain_archive_write_volumes(const char *path,
    const libain_archive_entry *entries, size_t count, int method,
    const char *password, unsigned threads, int overwrite, size_t volume_size)
{
    size_t len;
    if (!path || (len = strlen(path)) < 4 ||
        ain_stricmp(path + len - 4, ".ain") || volume_size < 32 ||
        volume_size > 0xFFFFFFu || !count)
        return LIBAIN_INVALID_ARGUMENT;
    return archive_write(path, entries, count, method, password, threads,
                         overwrite, volume_size);
}

void libain_archive_close(libain_archive *a)
{
    if (a) {
        size_t i;
        for (i = 0; i < a->volume_count; i++)
            libain_archive_close(a->volumes[i]);
        free(a->volumes);
        free(a->members);
        free(a->fragments);
        ain_close(&a->archive);
        free(a);
    }
}

static libain_status archive_read_file(const char *path, size_t limit,
                                       AinBuf *image)
{
    FILE *f;
    libain_status status = LIBAIN_OK;
    uint8_t bytes[8192];
    size_t n, initial = image->len;
    f = fopen(path, "rb");
    if (!f) return LIBAIN_IO_ERROR;
    while ((n = fread(bytes, 1, sizeof bytes, f)) != 0) {
        if (n > limit - (image->len - initial)) {
            status = LIBAIN_LIMIT_EXCEEDED;
            break;
        }
        if (ain_buf_put(image, bytes, n)) {
            status = LIBAIN_OUT_OF_MEMORY;
            break;
        }
    }
    if (ferror(f))
        status = LIBAIN_IO_ERROR;
    if (fclose(f))
        status = LIBAIN_IO_ERROR;
    return status;
}

static libain_status archive_parse_image(AinBuf *image, const char *password,
                                  size_t max_index_size, size_t max_span_size,
                                  int volume_part, libain_archive **result)
{
    libain_archive *a = NULL;
    libain_status status = LIBAIN_OK;
    size_t used, decoded;
    if (image->len < AIN_HDR_SIZE || image->p[0] != AIN_MAGIC) {
        status = LIBAIN_INVALID_DATA;
        goto out;
    }
    if (!volume_part && (image->p[3] & AIN_FLAG_MORE_VOLUMES)) {
        status = LIBAIN_UNSUPPORTED;
        goto out;
    }
    a = (libain_archive *)calloc(1, sizeof *a);
    if (!a) {
        status = LIBAIN_OUT_OF_MEMORY;
        goto out;
    }
    if (ain_open_image(&a->archive, image->p, image->len)) {
        status = LIBAIN_INVALID_DATA;
        goto out;
    }
    image->p = NULL;
    image->len = image->cap = 0;
    a->max_span_size = max_span_size;
    a->volume_part = volume_part;
    if (a->archive.idxoff < AIN_HDR_SIZE) {
        status = LIBAIN_INVALID_DATA;
        goto out;
    }
    if (ain_header_check(&a->archive)) {
        status = LIBAIN_CHECKSUM_ERROR;
        goto out;
    }
    status = libain_validate_block(a->archive.img + a->archive.idxoff,
                                    a->archive.n - a->archive.idxoff,
                                    max_index_size, &used, &decoded);
    if (status != LIBAIN_OK)
        goto out;
    if (ain_load_index_image(&a->archive) ||
        (uint32_t)a->archive.nrecs != a->archive.count ||
        a->archive.idx.len != decoded) {
        status = LIBAIN_INVALID_DATA;
        goto out;
    }
    if (a->archive.garbled && password) {
        uint16_t seed[3];
        uint16_t stored = (uint16_t)(a->archive.img[4] |
                                     ((unsigned)a->archive.img[5] << 8));
        ain_garble_seed(password, seed);
        if ((uint16_t)(seed[0] + seed[1] + seed[2]) != stored) {
            status = LIBAIN_INCORRECT_PASSWORD;
            goto out;
        }
        a->archive.enc = (uint8_t *)malloc(a->archive.idxoff);
        if (!a->archive.enc) {
            status = LIBAIN_OUT_OF_MEMORY;
            goto out;
        }
        memcpy(a->archive.enc, a->archive.img, a->archive.idxoff);
        ain_garble_xor(seed, a->archive.img + AIN_HDR_SIZE,
                       a->archive.idxoff - AIN_HDR_SIZE);
        a->archive.gseed_ok = 1;
    }
    *result = a;
    a = NULL;
out:
    libain_archive_close(a);
    return status;
}

static libain_status archive_open_image(const char *path, const char *password,
                                  size_t max_file_size, size_t max_index_size,
                                  size_t max_span_size, int volume_part,
                                  libain_archive **result)
{
    AinBuf image;
    libain_status status;
    ain_buf_init(&image);
    status = archive_read_file(path, max_file_size, &image);
    if (status == LIBAIN_OK)
        status = archive_parse_image(&image, password, max_index_size,
                                     max_span_size, volume_part, result);
    ain_buf_free(&image);
    return status;
}

static unsigned archive_u16(const uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static uint32_t archive_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void archive_put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static libain_status archive_open_stream_volumes(const char *path,
    const uint8_t *header, const char *password, size_t max_file_size,
    size_t max_index_size, size_t max_span_size, libain_archive **result)
{
    size_t len = strlen(path), base, files = 0, end;
    unsigned volume;
    char *volpath;
    AinBuf image, part;
    libain_status status = LIBAIN_INVALID_DATA;
    if (len < 4 || ain_stricmp(path + len - 4, ".ain") ||
        archive_u16(header + 6) != 0)
        return LIBAIN_INVALID_ARGUMENT;
    base = len - 4;
    volpath = (char *)malloc(base + 5);
    if (!volpath) return LIBAIN_OUT_OF_MEMORY;
    memcpy(volpath, path, base);
    ain_buf_init(&image);
    ain_buf_init(&part);
    if (ain_buf_put(&image, header, AIN_HDR_SIZE)) {
        status = LIBAIN_OUT_OF_MEMORY;
        goto done;
    }
    for (volume = 0; volume < 999; volume++) {
        AinArchive local;
        int more;
        uint32_t idxoff;
        part.len = 0;
        if (!volume) memcpy(volpath + base, path + base, 5);
        else snprintf(volpath + base, 5, ".%03u", volume);
        status = archive_read_file(volpath, max_file_size - files, &part);
        if (status != LIBAIN_OK) goto done;
        files += part.len;
        if (part.len < AIN_HDR_SIZE || part.p[0] != AIN_MAGIC ||
            part.p[2] == AIN_FLAG_VOLS || archive_u16(part.p + 6) != volume ||
            (part.p[1] & 15) != (header[1] & 15) ||
            !!(part.p[3] & AIN_FLAG_GARBLE) != !!(header[3] & AIN_FLAG_GARBLE) ||
            archive_u16(part.p + 8) != archive_u16(header + 8) ||
            ((header[3] & AIN_FLAG_GARBLE) &&
             archive_u16(part.p + 4) != archive_u16(header + 4))) {
            status = LIBAIN_INVALID_DATA;
            goto done;
        }
        more = (part.p[3] & AIN_FLAG_MORE_VOLUMES) != 0;
        idxoff = archive_u32(part.p + 14);
        if ((more && (idxoff != 0 || part.len <= AIN_HDR_SIZE)) ||
            (!more && (idxoff <= AIN_HDR_SIZE || idxoff >= part.len))) {
            status = LIBAIN_INVALID_DATA;
            goto done;
        }
        memset(&local, 0, sizeof local);
        local.img = part.p;
        local.n = part.len;
        local.idxoff = idxoff;
        if (ain_header_check(&local)) {
            status = LIBAIN_CHECKSUM_ERROR;
            goto done;
        }
        end = more ? part.len : idxoff;
        if (end - AIN_HDR_SIZE > UINT32_MAX - image.len) {
            status = LIBAIN_LIMIT_EXCEEDED;
            goto done;
        }
        if (ain_buf_put(&image, part.p + AIN_HDR_SIZE, end - AIN_HDR_SIZE)) {
            status = LIBAIN_OUT_OF_MEMORY;
            goto done;
        }
        if (!more) {
            uint16_t checksum;
            uint32_t final_index = (uint32_t)image.len;
            if (ain_buf_put(&image, part.p + idxoff, part.len - idxoff)) {
                status = LIBAIN_OUT_OF_MEMORY;
                goto done;
            }
            image.p[3] &= (uint8_t)~AIN_FLAG_MORE_VOLUMES;
            archive_put32(image.p + 14, final_index);
            checksum = ain_checksum(image.p + final_index, image.len - final_index);
            image.p[18] = (uint8_t)checksum;
            image.p[19] = (uint8_t)(checksum >> 8);
            checksum = (uint16_t)(ain_checksum(image.p, 22) ^ AIN_HDRXOR);
            image.p[22] = (uint8_t)checksum;
            image.p[23] = (uint8_t)(checksum >> 8);
            status = archive_parse_image(&image, password, max_index_size,
                                         max_span_size, 0, result);
            goto done;
        }
    }
    status = LIBAIN_INVALID_DATA;
done:
    ain_buf_free(&part);
    ain_buf_free(&image);
    free(volpath);
    return status;
}

static libain_status archive_open_slices(const char *path, const uint8_t *header,
    const char *password, size_t max_file_size, size_t max_index_size,
    size_t max_span_size, libain_archive **result)
{
    size_t len = strlen(path), base, first_size, frag, before;
    unsigned nvols = header[7], i;
    int first_is_ain;
    char *volpath;
    AinBuf image;
    libain_status status;
    if (len < 4 || path[len - 4] != '.' || nvols < 2)
        return LIBAIN_INVALID_DATA;
    first_is_ain = !ain_stricmp(path + len - 4, ".ain");
    if (!first_is_ain && strcmp(path + len - 4, ".001"))
        return LIBAIN_INVALID_ARGUMENT;
    base = len - 4;
    volpath = (char *)malloc(base + 5);
    if (!volpath) return LIBAIN_OUT_OF_MEMORY;
    memcpy(volpath, path, base);
    ain_buf_init(&image);
    status = archive_read_file(path, max_file_size, &image);
    if (status != LIBAIN_OK) goto done;
    first_size = image.len;
    frag = header[3] & AIN_FLAG_GARBLE ? first_size :
        (size_t)header[4] | ((size_t)header[5] << 8) | ((size_t)header[6] << 16);
    if (frag < 32 || first_size != frag) {
        status = LIBAIN_INVALID_DATA;
        goto done;
    }
    for (i = 1; i < nvols; i++) {
        snprintf(volpath + base, 5, ".%03u", first_is_ain ? i : i + 1);
        before = image.len;
        status = archive_read_file(volpath, max_file_size - image.len, &image);
        if (status != LIBAIN_OK) goto done;
        if (! (image.len - before) || image.len - before > frag ||
            (i + 1 < nvols && image.len - before != frag)) {
            status = LIBAIN_INVALID_DATA;
            goto done;
        }
    }
    status = archive_parse_image(&image, password, max_index_size,
                                 max_span_size, 0, result);
done:
    ain_buf_free(&image);
    free(volpath);
    return status;
}

static libain_status archive_add_fragments(libain_archive *a, size_t volume)
{
    libain_archive *v = a->volumes[volume];
    size_t i;
    for (i = 0; i < (size_t)v->archive.nrecs; i++) {
        const AinRec *r = &v->archive.recs[i];
        ArchiveMember *m;
        ArchiveFragment *grown;
        size_t index = a->member_count, j;
        for (j = 0; j < a->member_count; j++) {
            if (r->fragment_offset && a->members[j].continued &&
                a->members[j].info.size == r->fragment_offset &&
                !ain_stricmp(a->members[j].info.name, r->name)) {
                index = j;
                break;
            }
        }
        if (index == a->member_count) {
            ArchiveMember *members;
            if (r->fragment_offset || index >= 65535)
                return LIBAIN_INVALID_DATA;
            members = (ArchiveMember *)realloc(a->members,
                                        (index + 1) * sizeof *members);
            if (!members) return LIBAIN_OUT_OF_MEMORY;
            a->members = members;
            m = &members[index];
            memset(m, 0, sizeof *m);
            m->info.name = r->name;
            m->info.dos_timestamp = r->ts;
            m->info.attributes = r->attr;
            m->first = m->last = SIZE_MAX;
            a->member_count++;
        } else {
            m = &a->members[index];
            if (!m->continued || m->info.size != r->fragment_offset ||
                m->info.dos_timestamp != r->ts || m->info.attributes != r->attr)
                return LIBAIN_INVALID_DATA;
        }
        if (r->orig > UINT32_MAX - m->info.size ||
            r->orig > a->max_span_size - m->info.size)
            return LIBAIN_LIMIT_EXCEEDED;
        if (a->fragment_count == SIZE_MAX / sizeof *grown)
            return LIBAIN_LIMIT_EXCEEDED;
        grown = (ArchiveFragment *)realloc(a->fragments,
                                 (a->fragment_count + 1) * sizeof *grown);
        if (!grown) return LIBAIN_OUT_OF_MEMORY;
        a->fragments = grown;
        grown[a->fragment_count].volume = volume;
        grown[a->fragment_count].entry = i;
        grown[a->fragment_count].next = SIZE_MAX;
        if (m->last != SIZE_MAX)
            grown[m->last].next = a->fragment_count;
        else
            m->first = a->fragment_count;
        m->last = a->fragment_count++;
        m->info.size += r->orig;
        m->continued = (r->f22 & AIN_F_MORE_FRAGMENTS) != 0;
    }
    return LIBAIN_OK;
}

libain_status libain_archive_open(const char *path, const char *password,
                                  size_t max_file_size, size_t max_index_size,
                                  size_t max_span_size, libain_archive **result)
{
    uint8_t header[AIN_HDR_SIZE];
    FILE *f;
    size_t len, base_len, files = 0, indexes = 0, i;
    char *volpath;
    libain_archive *a = NULL;
    libain_status status;
    unsigned volume;
    if (!path || !result) return LIBAIN_INVALID_ARGUMENT;
    *result = NULL;
    f = fopen(path, "rb");
    if (!f) return LIBAIN_IO_ERROR;
    len = fread(header, 1, sizeof header, f);
    if (ferror(f)) {
        fclose(f);
        return LIBAIN_IO_ERROR;
    }
    if (fclose(f)) return LIBAIN_IO_ERROR;
    if (len < sizeof header || header[0] != AIN_MAGIC) return LIBAIN_INVALID_DATA;
    if (header[2] == AIN_FLAG_VOLS)
        return archive_open_slices(path, header, password, max_file_size,
                                   max_index_size, max_span_size, result);
    if (!(header[3] & AIN_FLAG_MORE_VOLUMES)) {
        size_t path_len = strlen(path);
        if (archive_u16(header + 6) != 0 && path_len >= 4 &&
            path[path_len - 4] == '.' &&
            path[path_len - 3] >= '0' && path[path_len - 3] <= '9' &&
            path[path_len - 2] >= '0' && path[path_len - 2] <= '9' &&
            path[path_len - 1] >= '0' && path[path_len - 1] <= '9')
            return LIBAIN_INVALID_ARGUMENT;
        return archive_open_image(path, password, max_file_size, max_index_size,
                                  max_span_size, 0, result);
    }
    if (!(header[14] | header[15] | header[16] | header[17]))
        return archive_open_stream_volumes(path, header, password, max_file_size,
                                          max_index_size, max_span_size, result);
    len = strlen(path);
    if (len < 4 || ain_stricmp(path + len - 4, ".ain") ||
        archive_u16(header + 6) != 0)
        return LIBAIN_INVALID_ARGUMENT;
    base_len = len - 4;
    if (base_len > SIZE_MAX - 5) return LIBAIN_LIMIT_EXCEEDED;
    volpath = (char *)malloc(base_len + 5);
    a = (libain_archive *)calloc(1, sizeof *a);
    if (!volpath || !a) {
        free(volpath);
        free(a);
        return LIBAIN_OUT_OF_MEMORY;
    }
    memcpy(volpath, path, base_len);
    a->max_span_size = max_span_size;
    status = LIBAIN_INVALID_DATA;
    for (volume = 0; volume < 999; volume++) {
        libain_archive *v = NULL;
        libain_archive **grown;
        if (!volume) memcpy(volpath + base_len, path + base_len, 5);
        else snprintf(volpath + base_len, 5, ".%03u", volume);
        status = archive_open_image(volpath, password, max_file_size - files,
                                    max_index_size - indexes, max_span_size, 1, &v);
        if (status != LIBAIN_OK) goto done;
        if (archive_u16(v->archive.img + 6) != volume ||
            v->archive.method != (header[1] & 15) ||
            v->archive.garbled != !!(header[3] & AIN_FLAG_GARBLE) ||
            (v->archive.garbled &&
             archive_u16(v->archive.img + 4) != archive_u16(header + 4))) {
            libain_archive_close(v);
            status = LIBAIN_INVALID_DATA;
            goto done;
        }
        files += v->archive.n;
        indexes += v->archive.idx.len;
        grown = (libain_archive **)realloc(a->volumes,
                                    (a->volume_count + 1) * sizeof *grown);
        if (!grown) {
            libain_archive_close(v);
            status = LIBAIN_OUT_OF_MEMORY;
            goto done;
        }
        a->volumes = grown;
        a->volumes[a->volume_count++] = v;
        status = archive_add_fragments(a, volume);
        if (status != LIBAIN_OK) goto done;
        if (!(v->archive.img[3] & AIN_FLAG_MORE_VOLUMES)) break;
    }
    if (volume == 999 || !a->member_count) {
        status = LIBAIN_INVALID_DATA;
        goto done;
    }
    for (i = 0; i < a->member_count; i++) {
        if (a->members[i].continued) {
            status = LIBAIN_INVALID_DATA;
            goto done;
        }
    }
    *result = a;
    a = NULL;
    status = LIBAIN_OK;
done:
    free(volpath);
    libain_archive_close(a);
    return status;
}

libain_status libain_archive_member_count(const libain_archive *a, size_t *count)
{
    if (!a || !count)
        return LIBAIN_INVALID_ARGUMENT;
    *count = a->volume_count ? a->member_count : (size_t)a->archive.nrecs;
    return LIBAIN_OK;
}

libain_status libain_archive_member(const libain_archive *a, size_t index,
                                     libain_member_info *info)
{
    const AinRec *r;
    if (!a || !info ||
        index >= (a->volume_count ? a->member_count : (size_t)a->archive.nrecs))
        return LIBAIN_INVALID_ARGUMENT;
    if (a->volume_count) {
        *info = a->members[index].info;
        return LIBAIN_OK;
    }
    r = &a->archive.recs[index];
    info->name = r->name;
    info->size = r->orig;
    info->dos_timestamp = r->ts;
    info->attributes = r->attr;
    return LIBAIN_OK;
}

static libain_status archive_span(const libain_archive *a, size_t target,
                                  ArchiveSpan *span)
{
    const AinArchive *archive = &a->archive;
    size_t i = 0;
    while (i < (size_t)archive->nrecs) {
        const AinRec *first = &archive->recs[i];
        size_t end = i, total = 0, prefix = 0, j;
        unsigned flags = first->f22 & 0x18;
        if (!a->volume_part && (first->f22 & AIN_F_MORE_FRAGMENTS))
            return LIBAIN_UNSUPPORTED;
        if (flags == AIN_F_SPAN_START) {
            while (!(archive->recs[end].f22 & AIN_F_SPAN_END)) {
                if (++end >= (size_t)archive->nrecs)
                    return LIBAIN_INVALID_DATA;
                if ((!a->volume_part && (archive->recs[end].f22 & AIN_F_MORE_FRAGMENTS)) ||
                    (archive->recs[end].f22 & AIN_F_SPAN_START))
                    return LIBAIN_INVALID_DATA;
            }
        } else if (flags != 0 && flags != AIN_F_STANDALONE) {
            return LIBAIN_INVALID_DATA;
        }
        for (j = i; j <= end; j++) {
            size_t len = archive->recs[j].orig;
            if (j == target) prefix = total;
            if (len > SIZE_MAX - total) return LIBAIN_LIMIT_EXCEEDED;
            total += len;
        }
        if (i <= target && target <= end) {
            const AinRec *last = &archive->recs[end];
            size_t off = first->off, comp = last->comp;
            if (total > a->max_span_size)
                return LIBAIN_LIMIT_EXCEEDED;
            if (off < AIN_HDR_SIZE || off > archive->idxoff ||
                comp > archive->idxoff - off)
                return LIBAIN_INVALID_DATA;
            span->first = i;
            span->last = end;
            span->offset = off;
            span->compressed = comp;
            span->decoded = total;
            span->member_offset = prefix;
            span->checksum = last->chk;
            return LIBAIN_OK;
        }
        i = end + 1;
    }
    return LIBAIN_INVALID_ARGUMENT;
}

static libain_status archive_check_span(const libain_archive *a,
                                        const ArchiveSpan *span)
{
    const AinArchive *archive = &a->archive;
    const uint8_t *stored = archive->enc ? archive->enc : archive->img;
    size_t consumed, decoded;
    libain_status status;
    if (archive->garbled && !archive->gseed_ok)
        return LIBAIN_PASSWORD_REQUIRED;
    if (ain_checksum(stored + span->offset, span->compressed) != span->checksum)
        return LIBAIN_CHECKSUM_ERROR;
    if (archive->method == AIN_M_STORE)
        return span->compressed == span->decoded ? LIBAIN_OK : LIBAIN_INVALID_DATA;
    if (a->volume_part) {
        AinDecS *d = ain_dec_open(span->decoded, 1);
        size_t in = span->compressed, out = 0;
        int rc;
        if (!d) return LIBAIN_OUT_OF_MEMORY;
        rc = ain_dec_run_sized(d, archive->img + span->offset, &in, NULL, &out);
        decoded = ain_dec_size(d);
        ain_dec_free(d);
        if (rc == AIN_DEC_INPUT) return LIBAIN_TRUNCATED;
        if (rc != AIN_DEC_DONE || decoded != span->decoded)
            return LIBAIN_INVALID_DATA;
        return LIBAIN_OK;
    }
    status = libain_validate_block(archive->img + span->offset,
                                   span->compressed, span->decoded,
                                   &consumed, &decoded);
    if (status == LIBAIN_LIMIT_EXCEEDED)
        return LIBAIN_INVALID_DATA;
    if (status != LIBAIN_OK)
        return status;
    return decoded == span->decoded ? LIBAIN_OK : LIBAIN_INVALID_DATA;
}

libain_status libain_archive_verify(const libain_archive *a)
{
    size_t i = 0;
    if (!a)
        return LIBAIN_INVALID_ARGUMENT;
    if (a->volume_count) {
        for (i = 0; i < a->volume_count; i++) {
            libain_status status = libain_archive_verify(a->volumes[i]);
            if (status != LIBAIN_OK) return status;
        }
        return LIBAIN_OK;
    }
    if (a->archive.garbled && !a->archive.gseed_ok)
        return LIBAIN_PASSWORD_REQUIRED;
    while (i < (size_t)a->archive.nrecs) {
        ArchiveSpan span;
        libain_status status = archive_span(a, i, &span);
        if (status != LIBAIN_OK)
            return status;
        status = archive_check_span(a, &span);
        if (status != LIBAIN_OK)
            return status;
        i = span.last + 1;
    }
    return LIBAIN_OK;
}

libain_status libain_archive_read(const libain_archive *a, size_t index,
                                  void *dst, size_t capacity, size_t *written)
{
    ArchiveSpan span;
    libain_status status;
    size_t member_size;
    if (!a || !written || (!dst && capacity) ||
        index >= (a->volume_count ? a->member_count : (size_t)a->archive.nrecs))
        return LIBAIN_INVALID_ARGUMENT;
    *written = 0;
    if (a->volume_count) {
        const ArchiveMember *m = &a->members[index];
        size_t fragment, pos = 0;
        for (fragment = m->first; fragment != SIZE_MAX;
             fragment = a->fragments[fragment].next) {
            const ArchiveFragment *part = &a->fragments[fragment];
            ArchiveSpan part_span;
            status = archive_span(a->volumes[part->volume], part->entry, &part_span);
            if (status == LIBAIN_OK)
                status = archive_check_span(a->volumes[part->volume], &part_span);
            if (status != LIBAIN_OK) return status;
        }
        if (capacity < m->info.size) {
            *written = m->info.size;
            return LIBAIN_OUTPUT_TOO_SMALL;
        }
        for (fragment = m->first; fragment != SIZE_MAX;
             fragment = a->fragments[fragment].next) {
            const ArchiveFragment *part = &a->fragments[fragment];
            size_t n = 0;
            void *output = dst ? (uint8_t *)dst + pos : NULL;
            status = libain_archive_read(a->volumes[part->volume], part->entry,
                                         output, capacity - pos, &n);
            if (status != LIBAIN_OK) return status;
            pos += n;
        }
        *written = pos;
        return LIBAIN_OK;
    }
    status = archive_span(a, index, &span);
    if (status != LIBAIN_OK) return status;
    status = archive_check_span(a, &span);
    if (status != LIBAIN_OK) return status;
    member_size = a->archive.recs[index].orig;
    if (capacity < member_size) {
        *written = member_size;
        return LIBAIN_OUTPUT_TOO_SMALL;
    }
    if (a->archive.method == AIN_M_STORE) {
        if (member_size)
            memcpy(dst, a->archive.img + span.offset + span.member_offset,
                   member_size);
    } else if (a->volume_part) {
        AinDecS *d = ain_dec_open(span.decoded, 0);
        size_t inpos = 0, outpos = 0;
        uint8_t buf[8192];
        int rc;
        if (!d) return LIBAIN_OUT_OF_MEMORY;
        do {
            size_t in = span.compressed - inpos, out = sizeof buf;
            size_t left, right;
            rc = ain_dec_run_sized(d, a->archive.img + span.offset + inpos, &in,
                                   buf, &out);
            inpos += in;
            left = outpos > span.member_offset ? outpos : span.member_offset;
            right = outpos + out;
            if (right > span.member_offset + member_size)
                right = span.member_offset + member_size;
            if (right > left)
                memcpy((uint8_t *)dst + left - span.member_offset,
                       buf + left - outpos, right - left);
            outpos += out;
        } while (rc == AIN_DEC_OUTPUT);
        ain_dec_free(d);
        if (rc != AIN_DEC_DONE || outpos != span.decoded)
            return LIBAIN_CODEC_ERROR;
    } else {
        libain_decoder *d = libain_decoder_create(span.decoded);
        size_t inpos = 0, outpos = 0;
        uint8_t buf[8192];
        if (!d) return LIBAIN_OUT_OF_MEMORY;
        do {
            size_t in = span.compressed - inpos, out = sizeof buf;
            size_t left, right;
            status = libain_decoder_process(d,
                a->archive.img + span.offset + inpos, &in, buf, &out, 1);
            inpos += in;
            left = outpos > span.member_offset ? outpos : span.member_offset;
            right = outpos + out;
            if (right > span.member_offset + member_size)
                right = span.member_offset + member_size;
            if (right > left)
                memcpy((uint8_t *)dst + left - span.member_offset,
                       buf + left - outpos, right - left);
            outpos += out;
        } while (status == LIBAIN_NEED_OUTPUT);
        libain_decoder_free(d);
        if (status != LIBAIN_STREAM_END || outpos != span.decoded)
            return LIBAIN_CODEC_ERROR;
    }
    *written = member_size;
    return LIBAIN_OK;
}

void libain_archive_editor_free(libain_archive_editor *e)
{
    if (e) {
        ain_free_entries(e->entries, e->count);
        free(e);
    }
}

libain_status libain_archive_editor_create(libain_archive *source, size_t limit,
                                            libain_archive_editor **result)
{
    libain_archive_editor *e;
    size_t i, total = 0;
    libain_status status;
    if (!result)
        return LIBAIN_INVALID_ARGUMENT;
    *result = NULL;
    if (source) {
        size_t count;
        libain_archive_member_count(source, &count);
        for (i = 0; i < count; i++) {
            libain_member_info info;
            size_t size;
            libain_archive_member(source, i, &info);
            size = info.size;
            if (size > limit - total ||
                size > (size_t)UINT32_MAX - AIN_HDR_SIZE - total)
                return LIBAIN_LIMIT_EXCEEDED;
            total += size;
        }
        status = libain_archive_verify(source);
        if (status != LIBAIN_OK)
            return status;
    }
    e = (libain_archive_editor *)calloc(1, sizeof *e);
    if (!e)
        return LIBAIN_OUT_OF_MEMORY;
    e->limit = limit;
    if (source && source->volume_count) {
        for (i = 0; i < source->member_count; i++) {
            libain_archive_entry entry;
            size_t written;
            uint8_t *data = (uint8_t *)malloc(source->members[i].info.size ?
                                              source->members[i].info.size : 1);
            if (!data) {
                libain_archive_editor_free(e);
                return LIBAIN_OUT_OF_MEMORY;
            }
            status = libain_archive_read(source, i, data,
                                         source->members[i].info.size, &written);
            entry.name = source->members[i].info.name;
            entry.data = data;
            entry.size = written;
            entry.dos_timestamp = source->members[i].info.dos_timestamp;
            entry.attributes = source->members[i].info.attributes;
            if (status == LIBAIN_OK) status = libain_archive_editor_add(e, &entry);
            free(data);
            if (status != LIBAIN_OK) {
                libain_archive_editor_free(e);
                return status;
            }
        }
    } else {
        e->total = total;
        if (source && ain_load_entries(&source->archive, &e->entries, &e->count)) {
            free(e);
            return LIBAIN_CODEC_ERROR;
        }
    }
    *result = e;
    return LIBAIN_OK;
}

libain_status libain_archive_editor_count(const libain_archive_editor *e,
                                           size_t *count)
{
    if (!e || !count)
        return LIBAIN_INVALID_ARGUMENT;
    *count = (size_t)e->count;
    return LIBAIN_OK;
}

static libain_status copy_entry(const libain_archive_entry *entry, AinEnt *out)
{
    size_t name_size;
    if (!archive_entry_valid(entry))
        return LIBAIN_INVALID_ARGUMENT;
    name_size = strlen(entry->name) + 1;
    memset(out, 0, sizeof *out);
    out->name = (char *)malloc(name_size);
    out->data = (uint8_t *)malloc(entry->size ? entry->size : 1);
    if (!out->name || !out->data) {
        free(out->name);
        free(out->data);
        return LIBAIN_OUT_OF_MEMORY;
    }
    memcpy(out->name, entry->name, name_size);
    if (entry->size)
        memcpy(out->data, entry->data, entry->size);
    out->n = entry->size;
    out->ts = entry->dos_timestamp;
    out->attr = entry->attributes;
    return LIBAIN_OK;
}

libain_status libain_archive_editor_add(libain_archive_editor *e,
                                         const libain_archive_entry *entry)
{
    AinEnt copy, *grown;
    libain_status status;
    if (!e || !archive_entry_valid(entry))
        return LIBAIN_INVALID_ARGUMENT;
    if (e->count == 65535 || entry->size > e->limit - e->total ||
        entry->size > (size_t)UINT32_MAX - AIN_HDR_SIZE - e->total)
        return LIBAIN_LIMIT_EXCEEDED;
    status = copy_entry(entry, &copy);
    if (status != LIBAIN_OK)
        return status;
    grown = (AinEnt *)realloc(e->entries, ((size_t)e->count + 1) * sizeof *grown);
    if (!grown) {
        free(copy.name);
        free(copy.data);
        return LIBAIN_OUT_OF_MEMORY;
    }
    e->entries = grown;
    e->entries[e->count++] = copy;
    e->total += copy.n;
    return LIBAIN_OK;
}

libain_status libain_archive_editor_replace(libain_archive_editor *e,
                                             size_t index,
                                             const libain_archive_entry *entry)
{
    AinEnt copy, *old;
    size_t remaining;
    libain_status status;
    if (!e || index >= (size_t)e->count || !archive_entry_valid(entry))
        return LIBAIN_INVALID_ARGUMENT;
    old = &e->entries[index];
    remaining = e->total - old->n;
    if (entry->size > e->limit - remaining ||
        entry->size > (size_t)UINT32_MAX - AIN_HDR_SIZE - remaining)
        return LIBAIN_LIMIT_EXCEEDED;
    status = copy_entry(entry, &copy);
    if (status != LIBAIN_OK)
        return status;
    free(old->name);
    free(old->data);
    *old = copy;
    e->total = remaining + copy.n;
    return LIBAIN_OK;
}

libain_status libain_archive_editor_remove(libain_archive_editor *e, size_t index)
{
    AinEnt *old;
    if (!e || index >= (size_t)e->count)
        return LIBAIN_INVALID_ARGUMENT;
    old = &e->entries[index];
    e->total -= old->n;
    free(old->name);
    free(old->data);
    memmove(old, old + 1, ((size_t)e->count - index - 1) * sizeof *old);
    e->count--;
    return LIBAIN_OK;
}

static libain_status archive_editor_write(const libain_archive_editor *e,
                                           const char *path, int method,
                                           const char *password, unsigned threads,
                                           int overwrite, size_t volume_size)
{
    libain_archive_entry *entries;
    libain_status status;
    int i;
    if (!e)
        return LIBAIN_INVALID_ARGUMENT;
    entries = (libain_archive_entry *)calloc(e->count ? (size_t)e->count : 1,
                                              sizeof *entries);
    if (!entries)
        return LIBAIN_OUT_OF_MEMORY;
    for (i = 0; i < e->count; i++) {
        entries[i].name = e->entries[i].name;
        entries[i].data = e->entries[i].data;
        entries[i].size = e->entries[i].n;
        entries[i].dos_timestamp = e->entries[i].ts;
        entries[i].attributes = e->entries[i].attr;
    }
    if (volume_size)
        status = libain_archive_write_volumes(path, entries, (size_t)e->count,
                                  method, password, threads, overwrite, volume_size);
    else
        status = libain_archive_write(path, entries, (size_t)e->count, method,
                                       password, threads, overwrite);
    free(entries);
    return status;
}

libain_status libain_archive_editor_write(const libain_archive_editor *e,
                                           const char *path, int method,
                                           const char *password, unsigned threads,
                                           int overwrite)
{
    return archive_editor_write(e, path, method, password, threads, overwrite, 0);
}

libain_status libain_archive_editor_write_volumes(const libain_archive_editor *e,
    const char *path, int method, const char *password, unsigned threads,
    int overwrite, size_t volume_size)
{
    if (!volume_size) return LIBAIN_INVALID_ARGUMENT;
    return archive_editor_write(e, path, method, password, threads, overwrite,
                                volume_size);
}
