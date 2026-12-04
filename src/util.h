#ifndef HACKJUKE_UTIL_H
#define HACKJUKE_UTIL_H

#include <stddef.h>

#define STRBUF_MAX_CAP (16u * 1024u * 1024u)

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} strbuf_t;

/* Initialize an empty string buffer. */
void sb_init(strbuf_t *sb);

/* Release memory held by a string buffer and reset fields. */
void sb_free(strbuf_t *sb);

/* Reset buffer length to zero without releasing capacity. */
void sb_reset(strbuf_t *sb);

/* Ensure capacity for at least `extra` additional bytes plus NUL. Returns 0 or -1. */
int sb_reserve(strbuf_t *sb, size_t extra);

/* Append `len` bytes from `s` to `sb`. Returns 0 on success or -1 on error/limit. */
int sb_append_len(strbuf_t *sb, const char *s, size_t len);

/* Append a NUL-terminated string to `sb`. Returns 0 on success or -1 on error. */
int sb_append(strbuf_t *sb, const char *s);

/* Append a formatted string to `sb`. Returns 0 on success or -1 on error. */
int sb_appendf(strbuf_t *sb, const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* Append `s` as a valid JSON double-quoted string (treats NULL as ""). */
int sb_append_json_str(strbuf_t *sb, const char *s);

/*
 * URL-decode `src` (length `src_len`) into `dst` (`dst_size` bytes including NUL).
 * Converts '+' to ' ' and '%XX' hex sequences; rejects invalid '%' and '%00'.
 * Returns decoded byte length, or -1 on invalid encoding or buffer overflow.
 */
int url_decode(const char *src, size_t src_len, char *dst, size_t dst_size);

/*
 * Extract and URL-decode parameter `key` from query string or form body `qs`.
 * Returns 1 if found, 0 if absent, or -1 on invalid encoding or truncation.
 */
int query_get_param(const char *qs, const char *key, char *out, size_t out_size);

/*
 * Strict integer parser: rejects empty strings, whitespace/trailing chars, and overflow.
 * Returns 0 on success, -1 on failure.
 */
int parse_int(const char *s, int *out);

/*
 * Strict finite double parser: rejects empty strings, trailing chars, NaN/Inf, and overflow.
 * Returns 0 on success, -1 on failure.
 */
int parse_double(const char *s, double *out);

#endif
