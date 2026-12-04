#define _POSIX_C_SOURCE 200809L
#include "net.h"
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <string.h>

static int is_v4_mapped(const unsigned char addr6[16]) {
    static const unsigned char v4_prefix[12] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff
    };
    return memcmp(addr6, v4_prefix, 12) == 0;
}

static int trim_copy(const char *s, char *dst, size_t dst_sz) {
    if (!s || !dst || dst_sz == 0) return -1;
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;
    if (len == 0 || len >= dst_sz) return -1;
    memcpy(dst, s, len);
    dst[len] = '\0';
    return 0;
}

int net_parse_ip(const char *s, net_ip_t *out) {
    if (!s || !out) return -1;
    char buf[64];
    if (trim_copy(s, buf, sizeof(buf)) != 0) return -1;

    memset(out, 0, sizeof(*out));
    if (inet_pton(AF_INET, buf, out->addr) == 1) {
        out->family = AF_INET;
        return 0;
    }
    unsigned char addr6[16];
    if (inet_pton(AF_INET6, buf, addr6) == 1) {
        if (is_v4_mapped(addr6)) {
            out->family = AF_INET;
            memcpy(out->addr, addr6 + 12, 4);
        } else {
            out->family = AF_INET6;
            memcpy(out->addr, addr6, 16);
        }
        return 0;
    }
    return -1;
}

int net_parse_cidr(const char *s, net_cidr_t *out) {
    if (!s || !out) return -1;
    char buf[80];
    if (trim_copy(s, buf, sizeof(buf)) != 0) return -1;

    memset(out, 0, sizeof(*out));
    char *slash = strchr(buf, '/');
    if (!slash) {
        net_ip_t ip;
        if (net_parse_ip(buf, &ip) != 0) return -1;
        out->family = ip.family;
        memcpy(out->addr, ip.addr, 16);
        out->prefix_len = (ip.family == AF_INET) ? 32 : 128;
        return 0;
    }

    *slash = '\0';
    const char *ip_str = buf;
    const char *pref_str = slash + 1;
    if (*ip_str == '\0' || *pref_str == '\0') return -1;

    int prefix = 0;
    if (parse_int(pref_str, &prefix) != 0) return -1;

    unsigned char addr4[4];
    if (inet_pton(AF_INET, ip_str, addr4) == 1) {
        if (prefix < 0 || prefix > 32) return -1;
        out->family = AF_INET;
        memcpy(out->addr, addr4, 4);
        out->prefix_len = prefix;
        return 0;
    }

    unsigned char addr6[16];
    if (inet_pton(AF_INET6, ip_str, addr6) == 1) {
        if (prefix < 0 || prefix > 128) return -1;
        if (is_v4_mapped(addr6) && prefix >= 96) {
            out->family = AF_INET;
            memcpy(out->addr, addr6 + 12, 4);
            out->prefix_len = prefix - 96;
        } else {
            out->family = AF_INET6;
            memcpy(out->addr, addr6, 16);
            out->prefix_len = prefix;
        }
        return 0;
    }

    return -1;
}

int net_cidr_list_add(net_cidr_list_t *list, const char *s) {
    if (!list || list->count >= NET_MAX_CIDRS) return -1;
    net_cidr_t cidr;
    if (net_parse_cidr(s, &cidr) != 0) return -1;
    list->items[list->count++] = cidr;
    return 0;
}

int net_cidr_matches(const net_cidr_t *cidr, const net_ip_t *ip) {
    if (!cidr || !ip || cidr->family != ip->family) return 0;

    int full_bytes = cidr->prefix_len / 8;
    int rem_bits = cidr->prefix_len % 8;
    if (full_bytes > 0 && memcmp(cidr->addr, ip->addr, (size_t)full_bytes) != 0) {
        return 0;
    }
    if (rem_bits > 0) {
        unsigned char mask = (unsigned char)(0xFFu << (8 - rem_bits));
        if ((cidr->addr[full_bytes] & mask) != (ip->addr[full_bytes] & mask)) {
            return 0;
        }
    }
    return 1;
}

int net_cidr_list_contains(const net_cidr_list_t *list, const net_ip_t *ip) {
    if (!list || !ip) return 0;
    for (size_t i = 0; i < list->count; i++) {
        if (net_cidr_matches(&list->items[i], ip)) {
            return 1;
        }
    }
    return 0;
}

static int net_ip_equal(const net_ip_t *a, const net_ip_t *b) {
    if (!a || !b || a->family != b->family) return 0;
    size_t len = (a->family == AF_INET) ? 4 : 16;
    return memcmp(a->addr, b->addr, len) == 0;
}

static int resolve_xff(const char *xff, const net_cidr_list_t *trusted_proxies, net_ip_t *out) {
    const char *end = xff + strlen(xff);

    while (end > xff) {
        const char *comma = end;
        while (comma > xff && *(comma - 1) != ',') {
            comma--;
        }

        size_t tok_len = (size_t)(end - comma);
        if (tok_len >= 64) return -1;

        char tok[64];
        memcpy(tok, comma, tok_len);
        tok[tok_len] = '\0';

        net_ip_t ip;
        if (net_parse_ip(tok, &ip) != 0) {
            return -1;
        }

        if (!net_cidr_list_contains(trusted_proxies, &ip)) {
            *out = ip;
            return 0;
        }

        if (comma == xff) break;
        end = comma - 1;
    }

    return -1;
}

int net_resolve_client_ip(const char *peer_ip_str, const char *xff, const char *x_real_ip,
                          const net_cidr_list_t *trusted_proxies, net_ip_t *out) {
    if (!out) return -1;
    net_ip_t peer_ip;
    if (net_parse_ip(peer_ip_str, &peer_ip) != 0) return -1;

    if (!trusted_proxies || trusted_proxies->count == 0 ||
        !net_cidr_list_contains(trusted_proxies, &peer_ip)) {
        *out = peer_ip;
        return 0;
    }

    int have_xff = (xff && *xff);
    int have_xri = (x_real_ip && *x_real_ip);
    if (!have_xff && !have_xri) {
        return -1;
    }

    net_ip_t xff_ip;
    if (have_xff) {
        if (resolve_xff(xff, trusted_proxies, &xff_ip) != 0) {
            return -1;
        }
    }

    net_ip_t xri_ip;
    if (have_xri) {
        if (net_parse_ip(x_real_ip, &xri_ip) != 0) {
            return -1;
        }
        if (net_cidr_list_contains(trusted_proxies, &xri_ip)) {
            return -1;
        }
    }

    if (have_xff && have_xri && !net_ip_equal(&xff_ip, &xri_ip)) {
        return -1;
    }

    *out = have_xff ? xff_ip : xri_ip;
    return 0;
}
