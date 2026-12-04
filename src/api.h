#ifndef HACKJUKE_API_H
#define HACKJUKE_API_H

#include "http.h"
#include "mpd.h"
#include "net.h"
#include <stddef.h>

typedef struct {
    mpd_client_t *mpd;
    char *theme_css;
    size_t theme_css_len;
    net_cidr_list_t allow_control;
    net_cidr_list_t trusted_proxies;
    net_host_list_t allow_hosts;
} api_ctx_t;

/* HTTP request dispatcher for static assets and API endpoints. */
void api_handle_request(const http_req_t *req, http_res_t *res, void *user_ctx);

#endif
