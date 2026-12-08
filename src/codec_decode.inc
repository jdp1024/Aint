/* Shared strict decoder implementation; intentionally included twice. */
int AIN_DEC_FUNCTION(AinDecS *d, const uint8_t *src, size_t *src_size,
                uint8_t *dst, size_t *dst_size)
{
    size_t si = 0, di = 0, sn = *src_size, dn = *dst_size;
    unsigned v;
    int r, result;
    for (;;) {
#if AIN_DEC_SIZED
        if (d->produced == d->output_limit &&
            (d->state == SD_INIT || d->state == SD_TOKEN))
            d->state = SD_DONE;
#endif
        switch (d->state) {
        case SD_INIT:
            if (!sd_read(d, src, sn, &si, 1, &v)) goto need_input;
            d->tree = 0;
            sd_next_tree(d);
            break;
        case SD_CLC_TAIL:
            if (!sd_read(d, src, sn, &si, 5, &v)) goto need_input;
            if (v >= 19) goto invalid;
            d->limit = 19 - v;
            d->state = SD_CLC_LENGTH;
            break;
        case SD_CLC_LENGTH:
            if (d->index == d->limit) {
                if (sd_build_tree(&d->clc, d->clc_lens, 19)) goto invalid;
                d->state = SD_TREE_TAIL;
                break;
            }
            if (!sd_read(d, src, sn, &si, 3, &v)) goto need_input;
            if (v == 7) {
                d->value = v;
                d->state = SD_CLC_EXT;
            } else {
                d->clc_lens[d->index++] = (int)v;
            }
            break;
        case SD_CLC_EXT:
            if (!sd_read(d, src, sn, &si, 1, &v)) goto need_input;
            if (v) {
                if (++d->value > 15) goto invalid;
            } else {
                d->clc_lens[d->index++] = (int)d->value;
                d->state = SD_CLC_LENGTH;
            }
            break;
        case SD_TREE_TAIL:
            if (!sd_read(d, src, sn, &si, 9, &v)) goto need_input;
            d->limit = d->tree ? AIN_SYMS_B : AIN_SYMS_A;
            if (v >= d->limit) goto invalid;
            d->limit -= v;
            d->index = 0;
            memset(d->lens[d->tree], 0, sizeof d->lens[d->tree]);
            d->state = SD_TREE_SYMBOL;
            break;
        case SD_TREE_SYMBOL:
            if (d->index >= d->limit) {
                unsigned count = d->tree ? AIN_SYMS_B : AIN_SYMS_A;
                if (sd_build_tree(&d->trees[d->tree], d->lens[d->tree],
                                  (int)count)) goto invalid;
                if (!d->tree) {
                    d->tree = 1;
                    sd_next_tree(d);
                } else {
                    d->state = SD_TOKEN;
                }
                break;
            }
            r = sd_symbol(d, &d->clc, src, sn, &si, &v);
            if (!r) goto need_input;
            if (r < 0) goto invalid;
            if (v == 0) {
                d->index++;
            } else if (v <= 2) {
                d->run_bits = v == 1 ? 4 : 9;
                d->state = SD_TREE_RUN;
            } else {
                if (v - 2 > 15) goto invalid;
                d->lens[d->tree][d->index++] = (int)v - 2;
            }
            break;
        case SD_TREE_RUN:
            if (!sd_read(d, src, sn, &si, d->run_bits, &v)) goto need_input;
            d->index += v + (d->run_bits == 4 ? 3 : 20);
            d->state = SD_TREE_SYMBOL;
            break;
        case SD_TOKEN:
            r = sd_symbol(d, &d->trees[0], src, sn, &si, &v);
            if (!r) goto need_input;
            if (r < 0) goto invalid;
            if (v < 256) {
                d->value = v;
                d->state = SD_LITERAL;
            } else {
                d->value = v - 256;
                if (d->value <= 1) {
                    d->distance = d->value + 1;
                    d->state = SD_LENGTH;
                } else {
                    d->state = SD_EXTRA;
                }
            }
            break;
        case SD_EXTRA:
            if (!sd_read(d, src, sn, &si, d->value - 1, &v)) goto need_input;
            if (v == AIN_EOF_EXTRA) {
                d->state = SD_MARKER;
            } else {
                d->distance = (1u << (d->value - 1)) + v + 1;
                d->state = SD_LENGTH;
            }
            break;
        case SD_MARKER:
            if (!sd_read(d, src, sn, &si, 1, &v)) goto need_input;
            if (v) {
                d->state = SD_DONE;
            } else {
                d->tree = 0;
                sd_next_tree(d);
            }
            break;
        case SD_LENGTH:
            r = sd_symbol(d, &d->trees[1], src, sn, &si, &v);
            if (!r) goto need_input;
            if (r < 0 || (d->distance > d->produced &&
                (size_t)d->distance - d->produced > AIN_PRE)) goto invalid;
            d->remaining = v + AIN_MINMATCH;
            d->state = SD_MATCH;
            break;
        case SD_LITERAL:
        case SD_MATCH:
            if (d->produced == d->output_limit) {
                d->state = SD_LIMIT;
                result = AIN_DEC_LIMIT;
                goto out;
            }
            if (!d->discard && di == dn) {
                result = AIN_DEC_OUTPUT;
                goto out;
            }
            v = d->state == SD_LITERAL ? d->value :
                d->window[(d->pos + AIN_WINDOW - d->distance) % AIN_WINDOW];
            d->window[d->pos] = (uint8_t)v;
            d->pos = (d->pos + 1) % AIN_WINDOW;
            if (!d->discard) dst[di++] = (uint8_t)v;
            d->produced++;
            if (d->state == SD_LITERAL || --d->remaining == 0)
                d->state = SD_TOKEN;
            break;
        case SD_DONE:
            result = AIN_DEC_DONE;
            goto out;
        case SD_LIMIT:
            result = AIN_DEC_LIMIT;
            goto out;
        default:
            result = AIN_DEC_INVALID;
            goto out;
        }
    }
need_input:
    result = AIN_DEC_INPUT;
    goto out;
invalid:
    d->state = SD_BAD;
    result = AIN_DEC_INVALID;
out:
    *src_size = si;
    *dst_size = di;
    return result;
}

