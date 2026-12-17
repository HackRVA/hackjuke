#define _POSIX_C_SOURCE 200809L
#include "api.h"
#include "assets.h"
#include "util.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

static void respond_error(http_res_t *res, int status, const char *msg, int include_mpd_flag) {
    res->status = status;
    res->content_type = "application/json; charset=utf-8";
    res->no_cache = 1;
    sb_reset(&res->body);
    sb_append(&res->body, "{\"ok\":false");
    if (include_mpd_flag) {
        sb_append(&res->body, ",\"mpd_connected\":false");
    }
    sb_append(&res->body, ",\"error\":");
    sb_append_json_str(&res->body, msg ? msg : "unknown error");
    sb_append(&res->body, "}");
}

static void finish_mpd_result(http_res_t *res, int rc, const char *err) {
    if (rc == 0) {
        http_res_set_json(res, 200, "{\"ok\":true}");
    } else if (rc == -2) {
        respond_error(res, 400, err, 0);
    } else if (rc == 1) {
        respond_error(res, 502, err, 0);
    } else {
        respond_error(res, 503, err, 0);
    }
}

static int req_get_param(const http_req_t *req, const char *key, char *out, size_t out_size) {
    if (req->body && req->body_len > 0) {
        int found = query_get_param(req->body, key, out, out_size);
        if (found != 0) {
            return found;
        }
    }
    if (req->query[0] != '\0') {
        return query_get_param(req->query, key, out, out_size);
    }
    return 0;
}

static int append_song_json(strbuf_t *sb, const mpd_song_t *s) {
    if (sb_append(sb, "{\"file\":") != 0) return -1;
    if (sb_append_json_str(sb, s->file) != 0) return -1;
    if (sb_append(sb, ",\"title\":") != 0) return -1;
    if (sb_append_json_str(sb, s->title) != 0) return -1;
    if (sb_append(sb, ",\"artist\":") != 0) return -1;
    if (sb_append_json_str(sb, s->artist) != 0) return -1;
    if (sb_append(sb, ",\"album\":") != 0) return -1;
    if (sb_append_json_str(sb, s->album) != 0) return -1;
    if (sb_appendf(sb, ",\"duration\":%.3f,\"id\":%d,\"pos\":%d}",
                   s->duration, s->id, s->pos) != 0) {
        return -1;
    }
    return 0;
}

static int req_can_control(const api_ctx_t *ctx, const http_req_t *req) {
    if (ctx->allow_control.count == 0) {
        return 1;
    }
    net_ip_t client_ip;
    const char *xff = NULL;
    if (req->has_xff) {
        xff = req->xff_invalid ? "invalid" : req->x_forwarded_for;
    }
    const char *xri = NULL;
    if (req->has_x_real_ip) {
        xri = req->x_real_ip_invalid ? "invalid" : req->x_real_ip;
    }
    if (net_resolve_client_ip(req->peer_ip, xff, xri,
                              &ctx->trusted_proxies, &client_ip) != 0) {
        return 0;
    }
    return net_cidr_list_contains(&ctx->allow_control, &client_ip);
}

static int is_trusted_proxy(const api_ctx_t *ctx, const http_req_t *req) {
    if (ctx->trusted_proxies.count == 0) {
        return 0;
    }
    net_ip_t peer_ip;
    if (net_parse_ip(req->peer_ip, &peer_ip) != 0) {
        return 0;
    }
    return net_cidr_list_contains(&ctx->trusted_proxies, &peer_ip);
}

static int require_csrf_safe(const api_ctx_t *ctx, const http_req_t *req, http_res_t *res) {
    if (!req->has_x_requested_with) {
        respond_error(res, 403, "CSRF check failed: missing X-Requested-With header", 0);
        return 0;
    }
    if (req->has_sec_fetch_site) {
        if (req->sec_fetch_site_invalid ||
            (strcasecmp(req->sec_fetch_site, "same-origin") != 0 &&
             strcasecmp(req->sec_fetch_site, "none") != 0)) {
            respond_error(res, 403, "CSRF check failed: cross-site request rejected", 0);
            return 0;
        }
    }
    if (req->has_origin) {
        if (req->origin_invalid) {
            respond_error(res, 403, "CSRF check failed: invalid Origin header", 0);
            return 0;
        }
        char ohost[NET_HOST_MAX_LEN];
        int oport = 0;
        if (net_parse_origin_host(req->origin, ohost, sizeof(ohost), &oport) != 0) {
            respond_error(res, 403, "CSRF check failed: invalid Origin header", 0);
            return 0;
        }
        if (ctx->allow_hosts.count > 0) {
            if (!net_host_list_contains(&ctx->allow_hosts, ohost)) {
                respond_error(res, 403, "CSRF check failed: untrusted Origin host", 0);
                return 0;
            }
        } else if (!is_trusted_proxy(ctx, req)) {
            if (!req->has_host || req->host_invalid ||
                !net_origin_matches_host(req->origin, req->host)) {
                respond_error(res, 403, "CSRF check failed: Origin does not match Host", 0);
                return 0;
            }
        }
    }
    return 1;
}

static int require_control(const api_ctx_t *ctx, const http_req_t *req, http_res_t *res) {
    if (!req_can_control(ctx, req)) {
        respond_error(res, 403, "spectator mode: control restricted to local network", 0);
        return 0;
    }
    return require_csrf_safe(ctx, req, res);
}

static void handle_status(const api_ctx_t *ctx, const http_req_t *req, http_res_t *res) {
    mpd_status_t st;
    mpd_song_t cur;
    int has_cur = 0;
    char err[256] = {0};
    int can_ctrl = req_can_control(ctx, req);

    int rc = mpd_get_status_and_current(ctx->mpd, &st, &cur, &has_cur, err, sizeof(err));
    if (rc != 0) {
        mpd_song_free(&cur);
        respond_error(res, rc == 1 ? 502 : 503, err, 1);
        return;
    }

    res->status = 200;
    res->content_type = "application/json; charset=utf-8";
    res->no_cache = 1;
    sb_reset(&res->body);

    sb_appendf(&res->body,
               "{\"ok\":true,\"mpd_connected\":true,\"can_control\":%s,\"status\":{\"state\":",
               can_ctrl ? "true" : "false");
    sb_append_json_str(&res->body, st.state);
    sb_appendf(&res->body,
               ",\"volume\":%d,\"repeat\":%d,\"random\":%d,\"single\":%d,\"consume\":%d,"
               "\"song\":%d,\"songid\":%d,\"elapsed\":%.3f,\"duration\":%.3f,"
               "\"playlist\":%lld,\"playlistlength\":%d,\"updating_db\":%d},\"current\":",
               st.volume, st.repeat, st.random, st.single, st.consume,
               st.song, st.songid, st.elapsed, st.duration,
               st.playlist, st.playlistlength, st.updating_db);

    if (has_cur) {
        append_song_json(&res->body, &cur);
    } else {
        sb_append(&res->body, "null");
    }
    sb_append(&res->body, "}");
    mpd_song_free(&cur);
}

static void handle_queue(mpd_client_t *mpd, http_res_t *res) {
    mpd_list_t list;
    mpd_list_init(&list);
    char err[256] = {0};

    int rc = mpd_get_queue(mpd, &list, err, sizeof(err));
    if (rc != 0) {
        mpd_list_free(&list);
        respond_error(res, rc == 1 ? 502 : 503, err, 0);
        return;
    }

    res->status = 200;
    res->content_type = "application/json; charset=utf-8";
    res->no_cache = 1;
    sb_reset(&res->body);
    sb_append(&res->body, "{\"ok\":true,\"queue\":[");
    for (size_t i = 0; i < list.song_count; i++) {
        if (i > 0) sb_append(&res->body, ",");
        append_song_json(&res->body, &list.songs[i]);
    }
    sb_append(&res->body, "]}");
    mpd_list_free(&list);
}

static void handle_browse(mpd_client_t *mpd, const http_req_t *req, http_res_t *res) {
    char path[1024] = {0};
    int found = query_get_param(req->query, "path", path, sizeof(path));
    if (found < 0) {
        respond_error(res, 400, "invalid path parameter", 0);
        return;
    }

    mpd_list_t list;
    mpd_list_init(&list);
    char err[256] = {0};
    int rc = mpd_browse(mpd, path, &list, err, sizeof(err));
    if (rc != 0) {
        mpd_list_free(&list);
        finish_mpd_result(res, rc, err);
        return;
    }

    res->status = 200;
    res->content_type = "application/json; charset=utf-8";
    res->no_cache = 1;
    sb_reset(&res->body);
    sb_append(&res->body, "{\"ok\":true,\"path\":");
    sb_append_json_str(&res->body, path);
    sb_append(&res->body, ",\"directories\":[");
    for (size_t i = 0; i < list.dir_count; i++) {
        if (i > 0) sb_append(&res->body, ",");
        sb_append_json_str(&res->body, list.dirs[i]);
    }
    sb_append(&res->body, "],\"files\":[");
    for (size_t i = 0; i < list.song_count; i++) {
        if (i > 0) sb_append(&res->body, ",");
        append_song_json(&res->body, &list.songs[i]);
    }
    sb_append(&res->body, "]}");
    mpd_list_free(&list);
}

static void handle_search(mpd_client_t *mpd, const http_req_t *req, http_res_t *res) {
    char q[512] = {0};
    int found = query_get_param(req->query, "q", q, sizeof(q));
    if (found <= 0 || q[0] == '\0') {
        respond_error(res, 400, "missing or invalid 'q' parameter", 0);
        return;
    }

    mpd_list_t list;
    mpd_list_init(&list);
    char err[256] = {0};
    int rc = mpd_search(mpd, q, &list, 250, err, sizeof(err));
    if (rc != 0) {
        mpd_list_free(&list);
        finish_mpd_result(res, rc, err);
        return;
    }

    res->status = 200;
    res->content_type = "application/json; charset=utf-8";
    res->no_cache = 1;
    sb_reset(&res->body);
    sb_append(&res->body, "{\"ok\":true,\"query\":");
    sb_append_json_str(&res->body, q);
    sb_append(&res->body, ",\"directories\":[");
    for (size_t i = 0; i < list.dir_count; i++) {
        if (i > 0) sb_append(&res->body, ",");
        sb_append_json_str(&res->body, list.dirs[i]);
    }
    sb_append(&res->body, "],\"files\":[");
    for (size_t i = 0; i < list.song_count; i++) {
        if (i > 0) sb_append(&res->body, ",");
        append_song_json(&res->body, &list.songs[i]);
    }
    sb_append(&res->body, "]}");
    mpd_list_free(&list);
}

static void handle_playlists(mpd_client_t *mpd, http_res_t *res) {
    mpd_playlists_t pl;
    mpd_playlists_init(&pl);
    char err[256] = {0};

    int rc = mpd_list_playlists(mpd, &pl, err, sizeof(err));
    if (rc != 0) {
        mpd_playlists_free(&pl);
        finish_mpd_result(res, rc, err);
        return;
    }

    res->status = 200;
    res->content_type = "application/json; charset=utf-8";
    res->no_cache = 1;
    sb_reset(&res->body);
    sb_append(&res->body, "{\"ok\":true,\"playlists\":[");
    for (size_t i = 0; i < pl.count; i++) {
        if (i > 0) sb_append(&res->body, ",");
        sb_append(&res->body, "{\"name\":");
        sb_append_json_str(&res->body, pl.items[i].name);
        sb_append(&res->body, ",\"last_modified\":");
        sb_append_json_str(&res->body, pl.items[i].last_modified);
        sb_append(&res->body, "}");
    }
    sb_append(&res->body, "]}");
    mpd_playlists_free(&pl);
}

static void handle_playlist_tracks(mpd_client_t *mpd, const http_req_t *req, http_res_t *res) {
    char name[512] = {0};
    if (query_get_param(req->query, "name", name, sizeof(name)) <= 0 || name[0] == '\0') {
        respond_error(res, 400, "missing or invalid 'name' parameter", 0);
        return;
    }

    mpd_list_t list;
    mpd_list_init(&list);
    char err[256] = {0};
    int rc = mpd_get_playlist_tracks(mpd, name, &list, err, sizeof(err));
    if (rc != 0) {
        mpd_list_free(&list);
        finish_mpd_result(res, rc, err);
        return;
    }

    res->status = 200;
    res->content_type = "application/json; charset=utf-8";
    res->no_cache = 1;
    sb_reset(&res->body);
    sb_append(&res->body, "{\"ok\":true,\"name\":");
    sb_append_json_str(&res->body, name);
    sb_append(&res->body, ",\"files\":[");
    for (size_t i = 0; i < list.song_count; i++) {
        if (i > 0) sb_append(&res->body, ",");
        append_song_json(&res->body, &list.songs[i]);
    }
    sb_append(&res->body, "]}");
    mpd_list_free(&list);
}

static int is_get_or_head(const char *method) {
    return strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0;
}

static int is_post(const char *method) {
    return strcmp(method, "POST") == 0;
}

void api_handle_request(const http_req_t *req, http_res_t *res, void *user_ctx) {
    api_ctx_t *ctx = (api_ctx_t *)user_ctx;
    mpd_client_t *mpd = ctx->mpd;
    const char *p = req->path;
    const char *m = req->method;

    if (ctx->allow_hosts.count > 0) {
        if (!req->has_host || req->host_invalid ||
            !net_host_list_contains(&ctx->allow_hosts, req->host)) {
            respond_error(res, 403, "forbidden host header", 0);
            return;
        }
    }

    /* Static assets */
    if (strcmp(p, "/") == 0 || strcmp(p, "/index.html") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        http_res_set_static(res, 200, "text/html; charset=utf-8",
                            asset_index_html, asset_index_html_len);
        return;
    }
    if (strcmp(p, "/style.css") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        http_res_set_static(res, 200, "text/css; charset=utf-8",
                            asset_style_css, asset_style_css_len);
        return;
    }
    if (strcmp(p, "/theme.css") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        static const char default_theme_css[] = "/* default theme */\n";
        if (ctx->theme_css) {
            http_res_set_static(res, 200, "text/css; charset=utf-8",
                                ctx->theme_css, ctx->theme_css_len);
        } else {
            http_res_set_static(res, 200, "text/css; charset=utf-8",
                                default_theme_css, sizeof(default_theme_css) - 1);
        }
        res->no_cache = 1;
        return;
    }
    if (strcmp(p, "/app.js") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        http_res_set_static(res, 200, "application/javascript; charset=utf-8",
                            asset_app_js, asset_app_js_len);
        return;
    }
    if (strcmp(p, "/hackjuke-banner.jpeg") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        http_res_set_static(res, 200, "image/jpeg",
                            asset_banner_jpeg, asset_banner_jpeg_len);
        return;
    }

    /* Read API endpoints */
    if (strcmp(p, "/api/status") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        handle_status(ctx, req, res);
        return;
    }
    if (strcmp(p, "/api/queue") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        handle_queue(mpd, res);
        return;
    }
    if (strcmp(p, "/api/browse") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        handle_browse(mpd, req, res);
        return;
    }
    if (strcmp(p, "/api/search") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        handle_search(mpd, req, res);
        return;
    }
    if (strcmp(p, "/api/playlists") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        handle_playlists(mpd, res);
        return;
    }
    if (strcmp(p, "/api/playlists/tracks") == 0) {
        if (!is_get_or_head(m)) {
            respond_error(res, 405, "method not allowed", 0);
            return;
        }
        handle_playlist_tracks(mpd, req, res);
        return;
    }

    /* Control API endpoints (POST only) */
    char err[256] = {0};

    if (strcmp(p, "/api/play") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char id_str[32] = {0};
        int found = req_get_param(req, "id", id_str, sizeof(id_str));
        if (found < 0) { respond_error(res, 400, "invalid 'id' parameter", 0); return; }
        int rc;
        if (found > 0 && id_str[0] != '\0') {
            int id = 0;
            if (parse_int(id_str, &id) != 0 || id < 0) {
                respond_error(res, 400, "invalid 'id' parameter", 0);
                return;
            }
            rc = mpd_playid(mpd, id, err, sizeof(err));
        } else {
            rc = mpd_play(mpd, err, sizeof(err));
        }
        finish_mpd_result(res, rc, err);
        return;
    }

    if (strcmp(p, "/api/pause") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char st_str[32] = {0};
        int found = req_get_param(req, "state", st_str, sizeof(st_str));
        if (found < 0) { respond_error(res, 400, "invalid 'state' parameter", 0); return; }
        int state = -1;
        if (found > 0 && st_str[0] != '\0') {
            if (parse_int(st_str, &state) != 0 || (state != 0 && state != 1)) {
                respond_error(res, 400, "'state' must be 0 or 1", 0);
                return;
            }
        }
        int rc = mpd_pause(mpd, state, err, sizeof(err));
        finish_mpd_result(res, rc, err);
        return;
    }

    if (strcmp(p, "/api/stop") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        finish_mpd_result(res, mpd_stop(mpd, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/next") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        finish_mpd_result(res, mpd_next(mpd, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/prev") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        finish_mpd_result(res, mpd_prev(mpd, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/seek") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char t_str[64] = {0};
        if (req_get_param(req, "time", t_str, sizeof(t_str)) <= 0 || t_str[0] == '\0') {
            respond_error(res, 400, "missing 'time' parameter", 0);
            return;
        }
        double sec = 0.0;
        if (parse_double(t_str, &sec) != 0 || sec < 0.0) {
            respond_error(res, 400, "'time' must be a non-negative number", 0);
            return;
        }
        finish_mpd_result(res, mpd_seek(mpd, sec, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/volume") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char v_str[32] = {0};
        if (req_get_param(req, "vol", v_str, sizeof(v_str)) <= 0 || v_str[0] == '\0') {
            respond_error(res, 400, "missing 'vol' parameter", 0);
            return;
        }
        int vol = 0;
        if (parse_int(v_str, &vol) != 0 || vol < 0 || vol > 100) {
            respond_error(res, 400, "'vol' must be an integer 0..100", 0);
            return;
        }
        finish_mpd_result(res, mpd_setvol(mpd, vol, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/mode") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char mode[32] = {0};
        char st_str[32] = {0};
        if (req_get_param(req, "mode", mode, sizeof(mode)) <= 0 ||
            req_get_param(req, "state", st_str, sizeof(st_str)) <= 0) {
            respond_error(res, 400, "missing 'mode' or 'state' parameter", 0);
            return;
        }
        int state = 0;
        if (parse_int(st_str, &state) != 0 || (state != 0 && state != 1)) {
            respond_error(res, 400, "'state' must be 0 or 1", 0);
            return;
        }
        finish_mpd_result(res, mpd_set_mode(mpd, mode, state, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/queue/add") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char uri[1024] = {0};
        if (req_get_param(req, "uri", uri, sizeof(uri)) <= 0 || uri[0] == '\0') {
            respond_error(res, 400, "missing 'uri' parameter", 0);
            return;
        }
        char play_str[16] = {0};
        int play_now = 0;
        if (req_get_param(req, "play", play_str, sizeof(play_str)) > 0) {
            if (strcmp(play_str, "1") == 0 || strcmp(play_str, "true") == 0) {
                play_now = 1;
            }
        }
        int rc = play_now ? mpd_add_and_play(mpd, uri, err, sizeof(err))
                          : mpd_add(mpd, uri, err, sizeof(err));
        finish_mpd_result(res, rc, err);
        return;
    }

    if (strcmp(p, "/api/queue/delete") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char id_str[32] = {0};
        if (req_get_param(req, "id", id_str, sizeof(id_str)) <= 0) {
            respond_error(res, 400, "missing 'id' parameter", 0);
            return;
        }
        int id = 0;
        if (parse_int(id_str, &id) != 0 || id < 0) {
            respond_error(res, 400, "invalid 'id' parameter", 0);
            return;
        }
        finish_mpd_result(res, mpd_deleteid(mpd, id, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/queue/move") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char id_str[32] = {0};
        char to_str[32] = {0};
        if (req_get_param(req, "id", id_str, sizeof(id_str)) <= 0 ||
            req_get_param(req, "to", to_str, sizeof(to_str)) <= 0) {
            respond_error(res, 400, "missing 'id' or 'to' parameter", 0);
            return;
        }
        int id = 0, to_pos = 0;
        if (parse_int(id_str, &id) != 0 || id < 0 ||
            parse_int(to_str, &to_pos) != 0 || to_pos < 0) {
            respond_error(res, 400, "invalid 'id' or 'to' parameter", 0);
            return;
        }
        finish_mpd_result(res, mpd_moveid(mpd, id, to_pos, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/queue/clear") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        finish_mpd_result(res, mpd_clear(mpd, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/queue/shuffle") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        finish_mpd_result(res, mpd_shuffle(mpd, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/update") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        finish_mpd_result(res, mpd_update(mpd, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/playlists/load") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char name[512] = {0};
        if (req_get_param(req, "name", name, sizeof(name)) <= 0 || name[0] == '\0') {
            respond_error(res, 400, "missing 'name' parameter", 0);
            return;
        }
        char rep_str[16] = {0};
        int replace = 0;
        if (req_get_param(req, "replace", rep_str, sizeof(rep_str)) > 0) {
            if (strcmp(rep_str, "1") == 0 || strcmp(rep_str, "true") == 0) {
                replace = 1;
            }
        }
        finish_mpd_result(res, mpd_load_playlist(mpd, name, replace, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/playlists/save") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char name[512] = {0};
        if (req_get_param(req, "name", name, sizeof(name)) <= 0 || name[0] == '\0') {
            respond_error(res, 400, "missing 'name' parameter", 0);
            return;
        }
        char ov_str[16] = {0};
        int overwrite = 0;
        if (req_get_param(req, "overwrite", ov_str, sizeof(ov_str)) > 0) {
            if (strcmp(ov_str, "1") == 0 || strcmp(ov_str, "true") == 0) {
                overwrite = 1;
            }
        }
        finish_mpd_result(res, mpd_save_playlist(mpd, name, overwrite, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/playlists/delete") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char name[512] = {0};
        if (req_get_param(req, "name", name, sizeof(name)) <= 0 || name[0] == '\0') {
            respond_error(res, 400, "missing 'name' parameter", 0);
            return;
        }
        finish_mpd_result(res, mpd_delete_playlist(mpd, name, err, sizeof(err)), err);
        return;
    }

    if (strcmp(p, "/api/playlists/delete_track") == 0) {
        if (!is_post(m)) { respond_error(res, 405, "method not allowed", 0); return; }
        if (!require_control(ctx, req, res)) return;
        char name[512] = {0};
        char pos_str[32] = {0};
        if (req_get_param(req, "name", name, sizeof(name)) <= 0 || name[0] == '\0' ||
            req_get_param(req, "pos", pos_str, sizeof(pos_str)) <= 0) {
            respond_error(res, 400, "missing 'name' or 'pos' parameter", 0);
            return;
        }
        int pos = 0;
        if (parse_int(pos_str, &pos) != 0 || pos < 0) {
            respond_error(res, 400, "invalid 'pos' parameter", 0);
            return;
        }
        finish_mpd_result(res, mpd_playlist_delete_track(mpd, name, pos, err, sizeof(err)), err);
        return;
    }

    respond_error(res, 404, "not found", 0);
}
