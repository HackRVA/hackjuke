#define _POSIX_C_SOURCE 200809L
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void sb_init(strbuf_t *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_free(strbuf_t *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_reset(strbuf_t *sb) {
    sb->len = 0;
    if (sb->data && sb->cap > 0) {
        sb->data[0] = '\0';
    }
}

int sb_reserve(strbuf_t *sb, size_t extra) {
    if (extra > STRBUF_MAX_CAP - sb->len - 1) {
        return -1;
    }
    size_t needed = sb->len + extra + 1;
    if (needed <= sb->cap) {
        return 0;
    }

    size_t new_cap = sb->cap > 0 ? sb->cap : 256;
    while (new_cap < needed) {
        if (new_cap >= STRBUF_MAX_CAP / 2) {
            new_cap = STRBUF_MAX_CAP;
            break;
        }
        new_cap *= 2;
    }
    if (new_cap < needed) {
        return -1;
    }

    char *p = realloc(sb->data, new_cap);
    if (!p) {
        return -1;
    }
    if (!sb->data) {
        p[0] = '\0';
    }
    sb->data = p;
    sb->cap = new_cap;
    return 0;
}

int sb_append_len(strbuf_t *sb, const char *s, size_t len) {
    if (len == 0) {
        return sb_reserve(sb, 0);
    }
    if (!s) {
        return -1;
    }
    if (sb_reserve(sb, len) != 0) {
        return -1;
    }
    memcpy(sb->data + sb->len, s, len);
    sb->len += len;
    sb->data[sb->len] = '\0';
    return 0;
}

int sb_append(strbuf_t *sb, const char *s) {
    if (!s) {
        return 0;
    }
    return sb_append_len(sb, s, strlen(s));
}

int sb_appendf(strbuf_t *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);

    if (n < 0) {
        va_end(ap_copy);
        return -1;
    }
    if (sb_reserve(sb, (size_t)n) != 0) {
        va_end(ap_copy);
        return -1;
    }
    vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap_copy);
    va_end(ap_copy);
    sb->len += (size_t)n;
    return 0;
}

int sb_append_json_str(strbuf_t *sb, const char *s) {
    if (!s) {
        s = "";
    }
    if (sb_append_len(sb, "\"", 1) != 0) {
        return -1;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        switch (c) {
        case '"':
            if (sb_append_len(sb, "\\\"", 2) != 0) return -1;
            break;
        case '\\':
            if (sb_append_len(sb, "\\\\", 2) != 0) return -1;
            break;
        case '\b':
            if (sb_append_len(sb, "\\b", 2) != 0) return -1;
            break;
        case '\f':
            if (sb_append_len(sb, "\\f", 2) != 0) return -1;
            break;
        case '\n':
            if (sb_append_len(sb, "\\n", 2) != 0) return -1;
            break;
        case '\r':
            if (sb_append_len(sb, "\\r", 2) != 0) return -1;
            break;
        case '\t':
            if (sb_append_len(sb, "\\t", 2) != 0) return -1;
            break;
        default:
            if (c < 0x20) {
                if (sb_appendf(sb, "\\u%04x", (unsigned int)c) != 0) return -1;
            } else {
                char ch = (char)c;
                if (sb_append_len(sb, &ch, 1) != 0) return -1;
            }
            break;
        }
    }
    return sb_append_len(sb, "\"", 1);
}

static int hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int url_decode(const char *src, size_t src_len, char *dst, size_t dst_size) {
    if (!dst || dst_size == 0) {
        return -1;
    }
    if (!src && src_len > 0) {
        return -1;
    }

    size_t out_len = 0;
    for (size_t i = 0; i < src_len; i++) {
        char c = src[i];
        unsigned char out_ch;
        if (c == '+') {
            out_ch = ' ';
        } else if (c == '%') {
            if (i + 2 >= src_len) {
                return -1;
            }
            int hi = hex_val((unsigned char)src[i + 1]);
            int lo = hex_val((unsigned char)src[i + 2]);
            if (hi < 0 || lo < 0) {
                return -1;
            }
            out_ch = (unsigned char)((hi << 4) | lo);
            if (out_ch == '\0') {
                return -1;
            }
            i += 2;
        } else {
            out_ch = (unsigned char)c;
        }

        if (out_len + 1 >= dst_size) {
            return -1;
        }
        dst[out_len++] = (char)out_ch;
    }
    dst[out_len] = '\0';
    return (int)out_len;
}

int query_get_param(const char *qs, const char *key, char *out, size_t out_size) {
    if (!key || !out || out_size == 0) {
        return -1;
    }
    if (!qs || !*qs) {
        return 0;
    }

    size_t key_len = strlen(key);
    const char *p = qs;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t pair_len = amp ? (size_t)(amp - p) : strlen(p);

        const char *eq = memchr(p, '=', pair_len);
        size_t raw_key_len = eq ? (size_t)(eq - p) : pair_len;

        char decoded_key[128];
        if (raw_key_len > 0 && raw_key_len < sizeof(decoded_key) * 3) {
            int klen = url_decode(p, raw_key_len, decoded_key, sizeof(decoded_key));
            if (klen >= 0 && (size_t)klen == key_len &&
                memcmp(decoded_key, key, key_len) == 0) {
                if (!eq) {
                    out[0] = '\0';
                    return 1;
                }
                const char *val = eq + 1;
                size_t val_len = pair_len - raw_key_len - 1;
                if (url_decode(val, val_len, out, out_size) < 0) {
                    return -1;
                }
                return 1;
            }
        }

        if (!amp) {
            break;
        }
        p = amp + 1;
    }
    return 0;
}

int parse_int(const char *s, int *out) {
    if (!s || !*s || !out) {
        return -1;
    }
    if (isspace((unsigned char)*s)) {
        return -1;
    }
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno == ERANGE || end == s || *end != '\0') {
        return -1;
    }
    if (v < INT_MIN || v > INT_MAX) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

int parse_double(const char *s, double *out) {
    if (!s || !*s || !out) {
        return -1;
    }
    if (isspace((unsigned char)*s)) {
        return -1;
    }
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (errno == ERANGE || end == s || *end != '\0') {
        return -1;
    }
    if (!isfinite(v)) {
        return -1;
    }
    *out = v;
    return 0;
}
