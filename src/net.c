#define _POSIX_C_SOURCE 200809L
#include "net.h"
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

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

static int parse_port_str(const char *s, int *port_out) {
    if (!s || !*s) return -1;
    long val = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        val = val * 10 + (*p - '0');
        if (val > 65535) return -1;
    }
    if (val < 1) return -1;
    *port_out = (int)val;
    return 0;
}

int net_extract_host(const char *authority, char *host_out, size_t host_out_sz, int *port_out) {
    if (!authority || !*authority || !host_out || host_out_sz == 0) {
        return -1;
    }
    for (const unsigned char *p = (const unsigned char *)authority; *p; p++) {
        unsigned char c = *p;
        if (c <= 0x20 || c >= 0x7f || c == '/' || c == '@' || c == '?' || c == '#') {
            return -1;
        }
    }

    const char *host_start = NULL;
    size_t host_len = 0;
    int port = 0;

    if (authority[0] == '[') {
        const char *close = strchr(authority + 1, ']');
        if (!close) return -1;
        host_start = authority + 1;
        host_len = (size_t)(close - host_start);
        if (host_len == 0 || host_len >= 64) return -1;

        char v6buf[64];
        memcpy(v6buf, host_start, host_len);
        v6buf[host_len] = '\0';
        unsigned char addr6[16];
        if (inet_pton(AF_INET6, v6buf, addr6) != 1) {
            return -1;
        }

        if (close[1] == ':') {
            if (parse_port_str(close + 2, &port) != 0) return -1;
        } else if (close[1] != '\0') {
            return -1;
        }
    } else {
        if (strchr(authority, '[') || strchr(authority, ']')) {
            return -1;
        }
        const char *colon = strchr(authority, ':');
        if (colon) {
            if (strchr(colon + 1, ':')) return -1;
            host_start = authority;
            host_len = (size_t)(colon - authority);
            if (parse_port_str(colon + 1, &port) != 0) return -1;
        } else {
            host_start = authority;
            host_len = strlen(authority);
        }
    }

    if (host_len == 0 || host_len >= host_out_sz) {
        return -1;
    }
    for (size_t i = 0; i < host_len; i++) {
        host_out[i] = (char)tolower((unsigned char)host_start[i]);
    }
    host_out[host_len] = '\0';
    if (port_out) {
        *port_out = port;
    }
    return 0;
}

int net_parse_origin_host(const char *origin, char *host_out, size_t host_out_sz, int *port_out) {
    if (!origin || !host_out || host_out_sz == 0) return -1;
    int def_port = 0;
    const char *auth = NULL;
    if (strncasecmp(origin, "http://", 7) == 0) {
        def_port = 80;
        auth = origin + 7;
    } else if (strncasecmp(origin, "https://", 8) == 0) {
        def_port = 443;
        auth = origin + 8;
    } else {
        return -1;
    }

    int port = 0;
    if (net_extract_host(auth, host_out, host_out_sz, &port) != 0) {
        return -1;
    }
    if (port == 0) {
        port = def_port;
    }
    if (port_out) {
        *port_out = port;
    }
    return 0;
}

int net_host_list_add(net_host_list_t *list, const char *s) {
    if (!list || list->count >= NET_MAX_HOSTS) return -1;
    char host[NET_HOST_MAX_LEN];
    int port = 0;
    if (net_extract_host(s, host, sizeof(host), &port) != 0 || port != 0) {
        return -1;
    }
    snprintf(list->items[list->count], NET_HOST_MAX_LEN, "%s", host);
    list->count++;
    return 0;
}

int net_host_list_contains(const net_host_list_t *list, const char *host_header) {
    if (!list || !host_header) return 0;
    char host[NET_HOST_MAX_LEN];
    if (net_extract_host(host_header, host, sizeof(host), NULL) != 0) {
        return 0;
    }
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->items[i], host) == 0) {
            return 1;
        }
    }
    return 0;
}

int net_origin_matches_host(const char *origin, const char *host_header) {
    char ohost[NET_HOST_MAX_LEN];
    char hhost[NET_HOST_MAX_LEN];
    int oport = 0;
    int hport = 0;
    if (net_parse_origin_host(origin, ohost, sizeof(ohost), &oport) != 0) {
        return 0;
    }
    if (net_extract_host(host_header, hhost, sizeof(hhost), &hport) != 0) {
        return 0;
    }
    if (strcmp(ohost, hhost) != 0) {
        return 0;
    }
    if (hport != 0) {
        return oport == hport;
    }
    return oport == 80 || oport == 443;
}
