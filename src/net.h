#ifndef HACKJUKE_NET_H
#define HACKJUKE_NET_H

#include <stddef.h>

#define NET_MAX_CIDRS 64

typedef struct {
    int family;             /* AF_INET or AF_INET6 */
    unsigned char addr[16]; /* 4 bytes for AF_INET, 16 for AF_INET6 */
} net_ip_t;

typedef struct {
    int family;
    unsigned char addr[16];
    int prefix_len;         /* 0..32 (IPv4) or 0..128 (IPv6) */
} net_cidr_t;

typedef struct {
    net_cidr_t items[NET_MAX_CIDRS];
    size_t count;
} net_cidr_list_t;

/* Parse an IPv4 or IPv6 string (normalizing ::ffff:a.b.c.d to AF_INET). Returns 0 or -1. */
int net_parse_ip(const char *s, net_ip_t *out);

/* Parse an IPv4 or IPv6 CIDR (e.g. "192.168.1.0/24" or "127.0.0.1"). Returns 0 or -1. */
int net_parse_cidr(const char *s, net_cidr_t *out);

/* Parse and append a CIDR string to `list`. Returns 0 or -1 on invalid input / full list. */
int net_cidr_list_add(net_cidr_list_t *list, const char *s);

/* Return 1 if `ip` falls within `cidr`, 0 otherwise. */
int net_cidr_matches(const net_cidr_t *cidr, const net_ip_t *ip);

/* Return 1 if `ip` matches any CIDR in `list`, 0 otherwise. */
int net_cidr_list_contains(const net_cidr_list_t *list, const net_ip_t *ip);

/*
 * Resolve effective client IP from TCP peer IP and optional proxy headers.
 * Only trusts `xff` / `x_real_ip` if `peer_ip_str` matches `trusted_proxies`.
 * Walks `xff` right-to-left and fails closed (-1) if headers from a trusted
 * proxy are missing, malformed, resolve only to trusted proxies, or disagree
 * between `xff` and `x_real_ip`.
 */
int net_resolve_client_ip(const char *peer_ip_str, const char *xff, const char *x_real_ip,
                          const net_cidr_list_t *trusted_proxies, net_ip_t *out);

#endif
