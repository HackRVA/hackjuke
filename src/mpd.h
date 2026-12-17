#ifndef HACKJUKE_MPD_H
#define HACKJUKE_MPD_H

#include "util.h"
#include <pthread.h>
#include <stddef.h>

#define MPD_RBUF_SIZE 8192

typedef struct {
    char state[16];
    int volume;
    int repeat;
    int random;
    int single;
    int consume;
    int song;
    int songid;
    double elapsed;
    double duration;
    long long playlist;
    int playlistlength;
    int updating_db;
} mpd_status_t;

typedef struct {
    char *file;
    char *title;
    char *artist;
    char *album;
    double duration;
    int id;
    int pos;
} mpd_song_t;

typedef struct {
    mpd_song_t *songs;
    size_t song_count;
    size_t song_cap;
    char **dirs;
    size_t dir_count;
    size_t dir_cap;
} mpd_list_t;

typedef struct {
    char *name;
    char *last_modified;
} mpd_playlist_t;

typedef struct {
    mpd_playlist_t *items;
    size_t count;
    size_t cap;
} mpd_playlists_t;

typedef struct {
    char host[256];
    char port[32];
    char password[128];
    int has_password;
    int fd;
    int connected;
    pthread_mutex_t lock;
    char rbuf[MPD_RBUF_SIZE];
    size_t rbuf_pos;
    size_t rbuf_len;
} mpd_client_t;

/* Initialize/destroy MPD client state (does not open socket until first command). */
int mpd_client_init(mpd_client_t *c, const char *host, const char *port, const char *password);
void mpd_client_destroy(mpd_client_t *c);

/* Free fields inside a song or list. */
void mpd_song_init(mpd_song_t *s);
void mpd_song_free(mpd_song_t *s);
void mpd_list_init(mpd_list_t *list);
void mpd_list_free(mpd_list_t *list);
void mpd_playlists_init(mpd_playlists_t *pl);
void mpd_playlists_free(mpd_playlists_t *pl);

/*
 * Escape an MPD command argument as "...".
 * Rejects strings containing '\r' or '\n' (returns -1) to prevent command injection.
 */
int mpd_escape_arg(strbuf_t *sb, const char *arg);

/*
 * Execute a raw single-line MPD command.
 * Returns: 0 on OK, 1 on MPD ACK (err populated), -1 on connection/I/O error (err populated).
 */
int mpd_exec(mpd_client_t *c, const char *cmd, strbuf_t *out, char *err, size_t err_sz);

/* Pure response parsers (exposed for unit testing). */
void mpd_parse_status(const char *resp, mpd_status_t *st);
void mpd_parse_song(const char *resp, mpd_song_t *song);
int mpd_parse_song_list(const char *resp, mpd_list_t *list, size_t max_items);
int mpd_parse_lsinfo(const char *resp, mpd_list_t *list, size_t max_items);
int mpd_parse_playlists(const char *resp, mpd_playlists_t *pl);
int mpd_merge_search_response(const char *resp, const char *query,
                              mpd_list_t *list, size_t max_items);

/* High-level thread-safe MPD API wrappers.
 * Return codes: 0 = OK, 1 = MPD ACK, -1 = connection/I/O error, -2 = invalid argument.
 */
int mpd_get_status_and_current(mpd_client_t *c, mpd_status_t *st, mpd_song_t *cur,
                               int *has_current, char *err, size_t err_sz);
int mpd_get_queue(mpd_client_t *c, mpd_list_t *list, char *err, size_t err_sz);
int mpd_browse(mpd_client_t *c, const char *path, mpd_list_t *list,
               char *err, size_t err_sz);
int mpd_search(mpd_client_t *c, const char *query, mpd_list_t *list,
               size_t max_items, char *err, size_t err_sz);

int mpd_play(mpd_client_t *c, char *err, size_t err_sz);
int mpd_playid(mpd_client_t *c, int id, char *err, size_t err_sz);
int mpd_pause(mpd_client_t *c, int state, char *err, size_t err_sz);
int mpd_stop(mpd_client_t *c, char *err, size_t err_sz);
int mpd_next(mpd_client_t *c, char *err, size_t err_sz);
int mpd_prev(mpd_client_t *c, char *err, size_t err_sz);
int mpd_seek(mpd_client_t *c, double seconds, char *err, size_t err_sz);
int mpd_setvol(mpd_client_t *c, int vol, char *err, size_t err_sz);
int mpd_set_mode(mpd_client_t *c, const char *mode, int state, char *err, size_t err_sz);
int mpd_add(mpd_client_t *c, const char *uri, char *err, size_t err_sz);
int mpd_add_and_play(mpd_client_t *c, const char *uri, char *err, size_t err_sz);
int mpd_deleteid(mpd_client_t *c, int id, char *err, size_t err_sz);
int mpd_moveid(mpd_client_t *c, int id, int to_pos, char *err, size_t err_sz);
int mpd_clear(mpd_client_t *c, char *err, size_t err_sz);
int mpd_shuffle(mpd_client_t *c, char *err, size_t err_sz);
int mpd_update(mpd_client_t *c, char *err, size_t err_sz);

/* Stored playlist operations */
int mpd_list_playlists(mpd_client_t *c, mpd_playlists_t *pl, char *err, size_t err_sz);
int mpd_get_playlist_tracks(mpd_client_t *c, const char *name, mpd_list_t *list,
                            char *err, size_t err_sz);
int mpd_load_playlist(mpd_client_t *c, const char *name, int replace,
                      char *err, size_t err_sz);
int mpd_save_playlist(mpd_client_t *c, const char *name, int overwrite,
                      char *err, size_t err_sz);
int mpd_delete_playlist(mpd_client_t *c, const char *name, char *err, size_t err_sz);
int mpd_playlist_delete_track(mpd_client_t *c, const char *name, int pos,
                              char *err, size_t err_sz);

#endif
