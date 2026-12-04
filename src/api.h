#ifndef HACKJUKE_API_H
#define HACKJUKE_API_H

#include "http.h"
#include "mpd.h"

/* HTTP request dispatcher for static assets and API endpoints. */
void api_handle_request(const http_req_t *req, http_res_t *res, void *user_ctx);

#endif
