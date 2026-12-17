#define _POSIX_C_SOURCE 200809L
#include "mpd.h"
#include "net.h"
#include "util.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void test_strbuf(void) {
    strbuf_t sb;
    sb_init(&sb);
    assert(sb_append(&sb, "hello") == 0);
    assert(sb_appendf(&sb, " %s %d", "world", 42) == 0);
    assert(strcmp(sb.data, "hello world 42") == 0);
    assert(sb.len == 14);

    sb_reset(&sb);
    assert(sb.len == 0);
    assert(sb.data[0] == '\0');
    assert(sb_append(&sb, "next") == 0);
    assert(strcmp(sb.data, "next") == 0);
    sb_free(&sb);
}

static void test_json_str(void) {
    strbuf_t sb;
    sb_init(&sb);

    assert(sb_append_json_str(&sb, NULL) == 0);
    assert(strcmp(sb.data, "\"\"") == 0);

    sb_reset(&sb);
    assert(sb_append_json_str(&sb, "a\"b\\c\n\r\t\b\f\x01z") == 0);
    assert(strcmp(sb.data, "\"a\\\"b\\\\c\\n\\r\\t\\b\\f\\u0001z\"") == 0);

    sb_free(&sb);
}

static void test_url_decode_and_query(void) {
    char buf[64];

    const char *enc = "hello+world%21%2F%3A";
    int n = url_decode(enc, strlen(enc), buf, sizeof(buf));
    assert(n == 14);
    assert(strcmp(buf, "hello world!/:") == 0);

    /* Reject embedded NUL */
    assert(url_decode("abc%00def", 9, buf, sizeof(buf)) == -1);
    /* Reject malformed percent */
    assert(url_decode("abc%2", 5, buf, sizeof(buf)) == -1);
    assert(url_decode("abc%ZZ", 6, buf, sizeof(buf)) == -1);
    /* Reject overflow */
    char tiny[4];
    assert(url_decode("abcd", 4, tiny, sizeof(tiny)) == -1);

    const char *qs = "a=1&uri=Rock%2Ftrack+01.flac&empty=&flag";
    assert(query_get_param(qs, "uri", buf, sizeof(buf)) == 1);
    assert(strcmp(buf, "Rock/track 01.flac") == 0);

    assert(query_get_param(qs, "empty", buf, sizeof(buf)) == 1);
    assert(strcmp(buf, "") == 0);

    assert(query_get_param(qs, "flag", buf, sizeof(buf)) == 1);
    assert(strcmp(buf, "") == 0);

    assert(query_get_param(qs, "missing", buf, sizeof(buf)) == 0);
    assert(query_get_param("bad=%ZZ", "bad", buf, sizeof(buf)) == -1);
}

static void test_numeric_parsers(void) {
    int iv = 0;
    assert(parse_int("0", &iv) == 0 && iv == 0);
    assert(parse_int("-42", &iv) == 0 && iv == -42);
    assert(parse_int("100", &iv) == 0 && iv == 100);
    assert(parse_int("", &iv) == -1);
    assert(parse_int(" 10", &iv) == -1);
    assert(parse_int("10abc", &iv) == -1);
    assert(parse_int("99999999999999999999", &iv) == -1);

    double dv = 0.0;
    assert(parse_double("0", &dv) == 0 && dv == 0.0);
    assert(parse_double("123.45", &dv) == 0 && fabs(dv - 123.45) < 1e-9);
    assert(parse_double("", &dv) == -1);
    assert(parse_double(" 1.0", &dv) == -1);
    assert(parse_double("1.0x", &dv) == -1);
    assert(parse_double("nan", &dv) == -1);
    assert(parse_double("inf", &dv) == -1);
}

static void test_mpd_escape(void) {
    strbuf_t sb;
    sb_init(&sb);

    assert(mpd_escape_arg(&sb, "Artist/My \"Song\"\\01.mp3") == 0);
    assert(strcmp(sb.data, "\"Artist/My \\\"Song\\\"\\\\01.mp3\"") == 0);

    sb_reset(&sb);
    assert(mpd_escape_arg(&sb, "bad\nstop") == -1);
    sb_reset(&sb);
    assert(mpd_escape_arg(&sb, "bad\rstop") == -1);

    sb_free(&sb);
}

static void test_mpd_parse_status(void) {
    const char *raw =
        "volume: 73\n"
        "repeat: 1\n"
        "random: 0\n"
        "single: 1\n"
        "consume: 0\n"
        "playlist: 19\n"
        "playlistlength: 4\n"
        "state: play\n"
        "song: 2\n"
        "songid: 14\n"
        "elapsed: 12.345\n"
        "duration: 180.500\n"
        "updating_db: 3\n";

    mpd_status_t st;
    mpd_parse_status(raw, &st);
    assert(strcmp(st.state, "play") == 0);
    assert(st.volume == 73);
    assert(st.repeat == 1);
    assert(st.random == 0);
    assert(st.single == 1);
    assert(st.consume == 0);
    assert(st.playlist == 19);
    assert(st.playlistlength == 4);
    assert(st.song == 2);
    assert(st.songid == 14);
    assert(fabs(st.elapsed - 12.345) < 1e-6);
    assert(fabs(st.duration - 180.5) < 1e-6);
    assert(st.updating_db == 3);

    /* Fallback time: e:d */
    const char *raw_legacy = "state: pause\ntime: 45:200\n";
    mpd_parse_status(raw_legacy, &st);
    assert(strcmp(st.state, "pause") == 0);
    assert(st.volume == -1);
    assert(fabs(st.elapsed - 45.0) < 1e-6);
    assert(fabs(st.duration - 200.0) < 1e-6);
}

static void test_mpd_parse_song_and_lists(void) {
    const char *song_raw =
        "file: cyber/track1.ogg\n"
        "Time: 100\n"
        "duration: 100.250\n"
        "Artist: Synth Wizard\n"
        "Title: Neon Solder\n"
        "Album: Bench Night\n"
        "Pos: 0\n"
        "Id: 7\n";

    mpd_song_t s;
    mpd_parse_song(song_raw, &s);
    assert(strcmp(s.file, "cyber/track1.ogg") == 0);
    assert(strcmp(s.artist, "Synth Wizard") == 0);
    assert(strcmp(s.title, "Neon Solder") == 0);
    assert(strcmp(s.album, "Bench Night") == 0);
    assert(fabs(s.duration - 100.25) < 1e-6);
    assert(s.pos == 0);
    assert(s.id == 7);
    mpd_song_free(&s);

    const char *list_raw =
        "file: a.wav\n"
        "Title: Alpha\n"
        "Time: 12\n"
        "Pos: 0\n"
        "Id: 1\n"
        "file: b.wav\n"
        "Title: Beta\n"
        "duration: 24.5\n"
        "Pos: 1\n"
        "Id: 2\n"
        "file: c.wav\n"
        "Title: Gamma\n";

    mpd_list_t list;
    assert(mpd_parse_song_list(list_raw, &list, 2) == 0);
    assert(list.song_count == 2);
    assert(strcmp(list.songs[0].file, "a.wav") == 0);
    assert(fabs(list.songs[0].duration - 12.0) < 1e-6);
    assert(strcmp(list.songs[1].file, "b.wav") == 0);
    assert(fabs(list.songs[1].duration - 24.5) < 1e-6);
    mpd_list_free(&list);

    const char *ls_raw =
        "directory: 80s\n"
        "Last-Modified: 2025-01-01T00:00:00Z\n"
        "playlist: favorites.m3u\n"
        "Last-Modified: 2025-01-02T00:00:00Z\n"
        "file: root.wav\n"
        "Last-Modified: 2025-01-03T00:00:00Z\n"
        "Time: 2\n"
        "duration: 2.125\n"
        "Title: Root Tone\n"
        "directory: chiptune\n";

    assert(mpd_parse_lsinfo(ls_raw, &list, 0) == 0);
    assert(list.dir_count == 2);
    assert(strcmp(list.dirs[0], "80s") == 0);
    assert(strcmp(list.dirs[1], "chiptune") == 0);
    assert(list.song_count == 1);
    assert(strcmp(list.songs[0].file, "root.wav") == 0);
    assert(strcmp(list.songs[0].title, "Root Tone") == 0);
    assert(fabs(list.songs[0].duration - 2.125) < 1e-6);
    mpd_list_free(&list);
}

static void test_net_cidr_and_proxy(void) {
    net_ip_t ip;
    assert(net_parse_ip(" 192.168.1.42 ", &ip) == 0);
    assert(ip.family == 2 || ip.family > 0);

    /* IPv4-mapped IPv6 normalizes to IPv4 */
    net_ip_t mapped;
    assert(net_parse_ip("::ffff:192.168.1.42", &mapped) == 0);
    assert(ip.family == mapped.family);
    assert(memcmp(ip.addr, mapped.addr, 4) == 0);

    assert(net_parse_ip("not-an-ip", &ip) == -1);
    assert(net_parse_ip("", &ip) == -1);

    net_cidr_t lan4;
    assert(net_parse_cidr("192.168.1.0/24", &lan4) == 0);
    assert(net_cidr_matches(&lan4, &mapped) == 1);
    assert(net_parse_ip("192.168.2.1", &ip) == 0);
    assert(net_cidr_matches(&lan4, &ip) == 0);

    net_cidr_t host4;
    assert(net_parse_cidr("10.0.5.9", &host4) == 0);
    assert(host4.prefix_len == 32);
    assert(net_parse_ip("10.0.5.9", &ip) == 0);
    assert(net_cidr_matches(&host4, &ip) == 1);

    net_cidr_t lan6;
    assert(net_parse_cidr("fd00:1234::/32", &lan6) == 0);
    assert(net_parse_ip("fd00:1234::99", &ip) == 0);
    assert(net_cidr_matches(&lan6, &ip) == 1);
    assert(net_parse_ip("fd00:9999::1", &ip) == 0);
    assert(net_cidr_matches(&lan6, &ip) == 0);

    assert(net_parse_cidr("192.168.1.0/33", &lan4) == -1);
    assert(net_parse_cidr("fd00::/129", &lan6) == -1);

    net_cidr_list_t proxies = {0};
    assert(net_cidr_list_add(&proxies, "127.0.0.1") == 0);
    assert(net_cidr_list_add(&proxies, "10.0.0.2") == 0);

    /* Untrusted peer: proxy headers must be ignored */
    assert(net_resolve_client_ip("203.0.113.7", "192.168.1.50", "192.168.1.50",
                                 &proxies, &ip) == 0);
    net_ip_t ext_expected;
    assert(net_parse_ip("203.0.113.7", &ext_expected) == 0);
    assert(ip.family == ext_expected.family && memcmp(ip.addr, ext_expected.addr, 4) == 0);

    /* Trusted proxy: spoofed leftmost XFF must be defeated by walking right-to-left */
    assert(net_resolve_client_ip("127.0.0.1", "192.168.1.50, 203.0.113.9", NULL,
                                 &proxies, &ip) == 0);
    net_ip_t ext9;
    assert(net_parse_ip("203.0.113.9", &ext9) == 0);
    assert(ip.family == ext9.family && memcmp(ip.addr, ext9.addr, 4) == 0);

    /* Multi-hop trusted proxy chain stops at real client */
    assert(net_resolve_client_ip("127.0.0.1", "192.168.1.50, 10.0.0.2", NULL,
                                 &proxies, &ip) == 0);
    net_ip_t lan50;
    assert(net_parse_ip("192.168.1.50", &lan50) == 0);
    assert(ip.family == lan50.family && memcmp(ip.addr, lan50.addr, 4) == 0);

    /* X-Real-IP fallback */
    assert(net_resolve_client_ip("127.0.0.1", "", "192.168.1.50",
                                 &proxies, &ip) == 0);
    assert(ip.family == lan50.family && memcmp(ip.addr, lan50.addr, 4) == 0);

    /* Fail closed on malformed XFF from trusted proxy */
    assert(net_resolve_client_ip("127.0.0.1", "192.168.1.50, garbage", NULL,
                                 &proxies, &ip) == -1);

    /* Both XFF and X-Real-IP agreeing (including spoofed leftmost XFF and v4-mapped IPv6) */
    assert(net_resolve_client_ip("127.0.0.1", "203.0.113.1, 192.168.1.50, 10.0.0.2",
                                 "192.168.1.50", &proxies, &ip) == 0);
    assert(ip.family == lan50.family && memcmp(ip.addr, lan50.addr, 4) == 0);

    assert(net_resolve_client_ip("127.0.0.1", "::ffff:192.168.1.50",
                                 "192.168.1.50", &proxies, &ip) == 0);
    assert(ip.family == lan50.family && memcmp(ip.addr, lan50.addr, 4) == 0);

    /* Fail closed when XFF and X-Real-IP disagree */
    assert(net_resolve_client_ip("127.0.0.1", "192.168.1.50", "203.0.113.5",
                                 &proxies, &ip) == -1);
    assert(net_resolve_client_ip("127.0.0.1", "203.0.113.5", "192.168.1.50",
                                 &proxies, &ip) == -1);

    /* Fail closed when trusted proxy omits forwarding headers */
    assert(net_resolve_client_ip("127.0.0.1", NULL, NULL, &proxies, &ip) == -1);
    assert(net_resolve_client_ip("127.0.0.1", "", "", &proxies, &ip) == -1);

    /* Fail closed when headers resolve only to trusted proxies */
    assert(net_resolve_client_ip("127.0.0.1", "127.0.0.1", NULL, &proxies, &ip) == -1);
    assert(net_resolve_client_ip("127.0.0.1", "127.0.0.1, 10.0.0.2", NULL, &proxies, &ip) == -1);
    assert(net_resolve_client_ip("127.0.0.1", NULL, "127.0.0.1", &proxies, &ip) == -1);
}

static void test_net_host_and_origin(void) {
    char host[NET_HOST_MAX_LEN];
    int port = -1;

    assert(net_extract_host("127.0.0.1", host, sizeof(host), &port) == 0);
    assert(strcmp(host, "127.0.0.1") == 0 && port == 0);

    assert(net_extract_host("JukeBox.Local:8080", host, sizeof(host), &port) == 0);
    assert(strcmp(host, "jukebox.local") == 0 && port == 8080);

    assert(net_extract_host("[::1]", host, sizeof(host), &port) == 0);
    assert(strcmp(host, "::1") == 0 && port == 0);

    assert(net_extract_host("[2001:DB8::1]:8443", host, sizeof(host), &port) == 0);
    assert(strcmp(host, "2001:db8::1") == 0 && port == 8443);

    assert(net_extract_host("", host, sizeof(host), &port) == -1);
    assert(net_extract_host("example.com:0", host, sizeof(host), &port) == -1);
    assert(net_extract_host("example.com:70000", host, sizeof(host), &port) == -1);
    assert(net_extract_host("example.com:abc", host, sizeof(host), &port) == -1);
    assert(net_extract_host("example.com/path", host, sizeof(host), &port) == -1);
    assert(net_extract_host("user@example.com", host, sizeof(host), &port) == -1);
    assert(net_extract_host("[::1", host, sizeof(host), &port) == -1);
    assert(net_extract_host("::1", host, sizeof(host), &port) == -1);

    assert(net_parse_origin_host("http://example.com", host, sizeof(host), &port) == 0);
    assert(strcmp(host, "example.com") == 0 && port == 80);

    assert(net_parse_origin_host("https://Example.COM:8443", host, sizeof(host), &port) == 0);
    assert(strcmp(host, "example.com") == 0 && port == 8443);

    assert(net_parse_origin_host("http://[::1]:8080", host, sizeof(host), &port) == 0);
    assert(strcmp(host, "::1") == 0 && port == 8080);

    assert(net_parse_origin_host("null", host, sizeof(host), &port) == -1);
    assert(net_parse_origin_host("http://example.com/foo", host, sizeof(host), &port) == -1);
    assert(net_parse_origin_host("http://user@example.com", host, sizeof(host), &port) == -1);
    assert(net_parse_origin_host("ftp://example.com", host, sizeof(host), &port) == -1);

    net_host_list_t hosts = {0};
    assert(net_host_list_add(&hosts, "JukeBox.Local") == 0);
    assert(net_host_list_add(&hosts, "[::1]") == 0);
    assert(net_host_list_add(&hosts, "bad.host:8080") == -1);
    assert(net_host_list_contains(&hosts, "jukebox.local:8080") == 1);
    assert(net_host_list_contains(&hosts, "JUKEBOX.LOCAL") == 1);
    assert(net_host_list_contains(&hosts, "[::1]:8080") == 1);
    assert(net_host_list_contains(&hosts, "evil.example:8080") == 0);

    assert(net_origin_matches_host("http://jukebox.local:8080", "JukeBox.Local:8080") == 1);
    assert(net_origin_matches_host("http://jukebox.local", "jukebox.local") == 1);
    assert(net_origin_matches_host("https://jukebox.local", "jukebox.local") == 1);
    assert(net_origin_matches_host("http://[::1]:8080", "[::1]:8080") == 1);
    assert(net_origin_matches_host("http://evil.example:8080", "jukebox.local:8080") == 0);
    assert(net_origin_matches_host("http://jukebox.local:9090", "jukebox.local:8080") == 0);
    assert(net_origin_matches_host("null", "jukebox.local:8080") == 0);
}

static void test_mpd_parse_playlists(void) {
    const char *raw =
        "playlist: Chill Mix\n"
        "Last-Modified: 2026-12-01T10:00:00Z\n"
        "playlist: Hack Night\n"
        "Last-Modified: 2026-12-04T15:00:00Z\n";

    mpd_playlists_t pl;
    assert(mpd_parse_playlists(raw, &pl) == 0);
    assert(pl.count == 2);
    assert(strcmp(pl.items[0].name, "Chill Mix") == 0);
    assert(strcmp(pl.items[0].last_modified, "2026-12-01T10:00:00Z") == 0);
    assert(strcmp(pl.items[1].name, "Hack Night") == 0);
    assert(strcmp(pl.items[1].last_modified, "2026-12-04T15:00:00Z") == 0);
    mpd_playlists_free(&pl);

    assert(mpd_parse_playlists("", &pl) == 0);
    assert(pl.count == 0);
    mpd_playlists_free(&pl);
}

static void test_mpd_search_merge(void) {
    mpd_list_t list;

    /* 1. Case-insensitive folder basename match */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: Pink Floyd/Dark Side of the Moon/01.flac\nTitle: Speak\n",
               "dark side", &list, 0) == 0);
    assert(list.dir_count == 1);
    assert(strcmp(list.dirs[0], "Pink Floyd/Dark Side of the Moon") == 0);
    assert(list.song_count == 1);
    mpd_list_free(&list);

    /* 2. Parent folder match does not flood child folders */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: Rock/80s/Synthwave/01.flac\nTitle: Grid\n",
               "rock", &list, 0) == 0);
    assert(list.dir_count == 1);
    assert(strcmp(list.dirs[0], "Rock") == 0);
    mpd_list_free(&list);

    /* 3. Multiple segments matching basename */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: Rock/Rock Opera/01.flac\nTitle: Overture\n",
               "rock", &list, 0) == 0);
    assert(list.dir_count == 2);
    assert(strcmp(list.dirs[0], "Rock") == 0);
    assert(strcmp(list.dirs[1], "Rock/Rock Opera") == 0);
    mpd_list_free(&list);

    /* 4. Query containing '/' */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: Rock/80s/Synthwave/01.flac\nTitle: Grid\n",
               "rock/80s", &list, 0) == 0);
    assert(list.dir_count == 1);
    assert(strcmp(list.dirs[0], "Rock/80s") == 0);
    mpd_list_free(&list);

    /* 5. Album tag match when folder name does not match */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: Compilations/misc_dir/01.mp3\nAlbum: Hackerspace Anthems\n",
               "anthems", &list, 0) == 0);
    assert(list.dir_count == 1);
    assert(strcmp(list.dirs[0], "Compilations/misc_dir") == 0);
    mpd_list_free(&list);

    /* 6. Artist match when Album is set and AlbumArtist is absent */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: Albums/DSOTM/01.flac\nArtist: Pink Floyd\nAlbum: Dark Side\n",
               "pink floyd", &list, 0) == 0);
    assert(list.dir_count == 1);
    assert(strcmp(list.dirs[0], "Albums/DSOTM") == 0);
    mpd_list_free(&list);

    /* 7. Compilation with AlbumArtist: Various Artists */
    const char *comp_raw =
        "file: Compilations/80s Hits/01.mp3\n"
        "Artist: a-ha\n"
        "AlbumArtist: Various Artists\n"
        "Album: Best of the 80s\n"
        "Title: Take On Me\n";
    mpd_list_init(&list);
    assert(mpd_merge_search_response(comp_raw, "a-ha", &list, 0) == 0);
    assert(list.dir_count == 0);
    assert(list.song_count == 1);
    mpd_list_free(&list);

    mpd_list_init(&list);
    assert(mpd_merge_search_response(comp_raw, "various", &list, 0) == 0);
    assert(list.dir_count == 1);
    assert(strcmp(list.dirs[0], "Compilations/80s Hits") == 0);
    mpd_list_free(&list);

    /* 8. Track-title-only match yields 0 dirs and 1 song */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: Pink Floyd/Dark Side of the Moon/04.flac\nTitle: Time\n",
               "time", &list, 0) == 0);
    assert(list.dir_count == 0);
    assert(list.song_count == 1);
    mpd_list_free(&list);

    /* 9. Root-level file with matching Album tag never emits "" */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: track.mp3\nAlbum: Root Album\n",
               "root", &list, 0) == 0);
    assert(list.dir_count == 0);
    assert(list.song_count == 1);
    mpd_list_free(&list);

    /* 10. Merging two responses deduplicates and sorts dirs case-insensitively */
    mpd_list_init(&list);
    assert(mpd_merge_search_response(
               "file: zebra/best/01.mp3\nAlbum: Best\n"
               "file: Alpha/best/01.mp3\nAlbum: Best\n",
               "best", &list, 0) == 0);
    assert(mpd_merge_search_response(
               "file: Alpha/best/01.mp3\nAlbum: Best\n"
               "file: beta/best/02.mp3\nTitle: Best Song\n",
               "best", &list, 0) == 0);
    assert(list.song_count == 3);
    assert(list.dir_count == 3);
    assert(strcmp(list.dirs[0], "Alpha/best") == 0);
    assert(strcmp(list.dirs[1], "beta/best") == 0);
    assert(strcmp(list.dirs[2], "zebra/best") == 0);
    mpd_list_free(&list);

    /* 11. max_items cap: songs capped, dirs beyond song cap still collected, dirs capped */
    const char *cap_raw =
        "file: Artists/One/01.mp3\nTitle: Match 1\n"
        "file: Artists/Two/01.mp3\nTitle: Match 2\n"
        "file: MatchDirA/01.mp3\nTitle: T3\n"
        "file: MatchDirB/01.mp3\nTitle: T4\n"
        "file: MatchDirC/01.mp3\nTitle: T5\n";
    mpd_list_init(&list);
    assert(mpd_merge_search_response(cap_raw, "match", &list, 2) == 0);
    assert(list.song_count == 2);
    assert(strcmp(list.songs[0].file, "Artists/One/01.mp3") == 0);
    assert(strcmp(list.songs[1].file, "Artists/Two/01.mp3") == 0);
    assert(list.dir_count == 2);
    assert(strcmp(list.dirs[0], "MatchDirA") == 0);
    assert(strcmp(list.dirs[1], "MatchDirB") == 0);
    mpd_list_free(&list);
}

int main(void) {
    test_strbuf();
    test_json_str();
    test_url_decode_and_query();
    test_numeric_parsers();
    test_mpd_escape();
    test_mpd_parse_status();
    test_mpd_parse_song_and_lists();
    test_net_cidr_and_proxy();
    test_net_host_and_origin();
    test_mpd_parse_playlists();
    test_mpd_search_merge();
    printf("All unit tests passed!\n");
    return 0;
}
