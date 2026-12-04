#define _POSIX_C_SOURCE 200809L
#include "mpd.h"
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

int main(void) {
    test_strbuf();
    test_json_str();
    test_url_decode_and_query();
    test_numeric_parsers();
    test_mpd_escape();
    test_mpd_parse_status();
    test_mpd_parse_song_and_lists();
    printf("All unit tests passed!\n");
    return 0;
}
