#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
HACKJUKE_BIN="$ROOT_DIR/hackjuke"
TMPDIR_E2E="$(mktemp -d)"
MPD_PID=""
HJ_PID=""

cleanup() {
    set +e
    if [[ -n "$HJ_PID" ]] && kill -0 "$HJ_PID" 2>/dev/null; then
        kill -TERM "$HJ_PID" 2>/dev/null
        wait "$HJ_PID" 2>/dev/null
    fi
    if [[ -n "$MPD_PID" ]] && kill -0 "$MPD_PID" 2>/dev/null; then
        kill -TERM "$MPD_PID" 2>/dev/null
        wait "$MPD_PID" 2>/dev/null
    fi
    rm -rf "$TMPDIR_E2E"
}
trap cleanup EXIT

mkdir -p "$TMPDIR_E2E/music/sub" "$TMPDIR_E2E/playlists"

# Generate two valid 2-second silent WAV files
python3 - "$TMPDIR_E2E/music/track_alpha.wav" "$TMPDIR_E2E/music/sub/track_beta.wav" <<'PY'
import sys, wave
for path in sys.argv[1:]:
    with wave.open(path, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(8000)
        wf.writeframes(b"\x00\x00" * 16000)
PY

MPD_PORT=16600
HTTP_PORT=18080
BASE_URL="http://127.0.0.1:$HTTP_PORT"

cat > "$TMPDIR_E2E/mpd.conf" <<EOF
music_directory "$TMPDIR_E2E/music"
playlist_directory "$TMPDIR_E2E/playlists"
db_file "$TMPDIR_E2E/mpd.db"
state_file "$TMPDIR_E2E/mpd.state"
bind_to_address "127.0.0.1"
port "$MPD_PORT"
log_file "$TMPDIR_E2E/mpd.log"

audio_output {
    type "null"
    name "Null Output"
    mixer_type "software"
}
EOF

mpd --no-daemon "$TMPDIR_E2E/mpd.conf" >"$TMPDIR_E2E/mpd_stdout.log" 2>&1 &
MPD_PID=$!

# Wait for MPD to accept connections
for _ in $(seq 1 40); do
    if python3 -c "import socket; s=socket.create_connection(('127.0.0.1', $MPD_PORT), 0.5); s.close()" 2>/dev/null; then
        break
    fi
    sleep 0.1
done

"$HACKJUKE_BIN" -b 127.0.0.1 -p "$HTTP_PORT" -H 127.0.0.1 -P "$MPD_PORT" -t 4 >"$TMPDIR_E2E/hj.log" 2>&1 &
HJ_PID=$!

for _ in $(seq 1 40); do
    if curl -sf "$BASE_URL/api/status" >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done

echo "[e2e] Checking static routes and HTTP semantics..."
test "$(curl -s -o /dev/null -w '%{http_code}' "$BASE_URL/")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' "$BASE_URL/style.css")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' "$BASE_URL/theme.css")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST "$BASE_URL/theme.css")" = "405"
test "$(curl -s -o /dev/null -w '%{http_code}' "$BASE_URL/app.js")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST "$BASE_URL/hackjuke-banner.jpeg")" = "405"
BANNER_OUT="$TMPDIR_E2E/banner.jpeg"
BANNER_META="$(curl -sf -w '%{http_code} %{content_type}' -o "$BANNER_OUT" "$BASE_URL/hackjuke-banner.jpeg")"
test "$BANNER_META" = "200 image/jpeg"
cmp -s "$ROOT_DIR/hackjuke-banner.jpeg" "$BANNER_OUT"
test "$(curl -s -o /dev/null -w '%{http_code}' "$BASE_URL/nope")" = "404"
test "$(curl -s -o /dev/null -w '%{http_code}' "$BASE_URL/api/play")" = "405"

# HEAD / must have Content-Length > 0 and an empty body
python3 - "$HTTP_PORT" <<'PY'
import http.client, sys
conn = http.client.HTTPConnection("127.0.0.1", int(sys.argv[1]), timeout=5)
conn.request("HEAD", "/")
resp = conn.getresponse()
body = resp.read()
cl = int(resp.getheader("Content-Length", "0"))
assert resp.status == 200, resp.status
assert cl > 0, cl
assert len(body) == 0, len(body)
conn.close()
PY

echo "[e2e] Checking MPD status & DB scan..."
STATUS_JSON="$(curl -sf "$BASE_URL/api/status")"
python3 - "$STATUS_JSON" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert d["mpd_connected"] is True
PY

curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/update" >/dev/null

# Wait until browse shows both track_alpha.wav and sub
BROWSE_JSON=""
for _ in $(seq 1 50); do
    BROWSE_JSON="$(curl -sf "$BASE_URL/api/browse?path=")"
    if echo "$BROWSE_JSON" | grep -q "track_alpha.wav" && echo "$BROWSE_JSON" | grep -q '"sub"'; then
        break
    fi
    sleep 0.1
done

python3 - "$BROWSE_JSON" <<'PY'
import json, sys
raw = sys.argv[1]
d = json.loads(raw)
assert d["ok"] is True, raw
assert "sub" in d["directories"], raw
assert any(f["file"] == "track_alpha.wav" for f in d["files"]), raw
PY

SEARCH_JSON="$(curl -sf "$BASE_URL/api/search?q=track_beta")"
python3 - "$SEARCH_JSON" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert d["directories"] == []
assert any(f["file"] == "sub/track_beta.wav" for f in d["files"])
PY

SEARCH_DIR_JSON="$(curl -sf "$BASE_URL/api/search?q=SUB")"
python3 - "$SEARCH_DIR_JSON" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert "sub" in d["directories"]
assert any(f["file"] == "sub/track_beta.wav" for f in d["files"])
PY

echo "[e2e] Checking queue & playback controls..."
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "uri=track_alpha.wav" "$BASE_URL/api/queue/add" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "uri=sub/track_beta.wav" "$BASE_URL/api/queue/add" >/dev/null

QUEUE_JSON="$(curl -sf "$BASE_URL/api/queue")"
IDS="$(python3 - "$QUEUE_JSON" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert len(d["queue"]) == 2
assert d["queue"][0]["file"] == "track_alpha.wav"
assert d["queue"][1]["file"] == "sub/track_beta.wav"
print(d["queue"][0]["id"], d["queue"][1]["id"])
PY
)"
ID1="${IDS%% *}"
ID2="${IDS##* }"

curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/play" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "vol=42" "$BASE_URL/api/volume" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "mode=repeat&state=1" "$BASE_URL/api/mode" >/dev/null

STATUS_PLAY="$(curl -sf "$BASE_URL/api/status")"
python3 - "$STATUS_PLAY" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["status"]["state"] == "play"
assert d["status"]["volume"] == 42
assert d["status"]["repeat"] == 1
PY

curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "state=1" "$BASE_URL/api/pause" >/dev/null
STATUS_PAUSE="$(curl -sf "$BASE_URL/api/status")"
python3 - "$STATUS_PAUSE" <<'PY'
import json, sys
assert json.loads(sys.argv[1])["status"]["state"] == "pause"
PY

curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "state=0" "$BASE_URL/api/pause" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/next" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/prev" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/stop" >/dev/null

echo "[e2e] Checking queue move/delete/clear & injection guard..."
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "id=$ID2&to=0" "$BASE_URL/api/queue/move" >/dev/null
QUEUE_MOVED="$(curl -sf "$BASE_URL/api/queue")"
python3 - "$QUEUE_MOVED" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["queue"][0]["file"] == "sub/track_beta.wav"
PY

curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "id=$ID1" "$BASE_URL/api/queue/delete" >/dev/null
QUEUE_DEL="$(curl -sf "$BASE_URL/api/queue")"
python3 - "$QUEUE_DEL" <<'PY'
import json, sys
assert len(json.loads(sys.argv[1])["queue"]) == 1
PY

curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/queue/clear" >/dev/null
QUEUE_CLR="$(curl -sf "$BASE_URL/api/queue")"
python3 - "$QUEUE_CLR" <<'PY'
import json, sys
assert len(json.loads(sys.argv[1])["queue"]) == 0
PY

echo "[e2e] Checking MPD stored playlists..."
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "uri=track_alpha.wav" "$BASE_URL/api/queue/add" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "uri=sub/track_beta.wav" "$BASE_URL/api/queue/add" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "name=chill_mix" "$BASE_URL/api/playlists/save" >/dev/null

PL_LIST="$(curl -sf "$BASE_URL/api/playlists")"
python3 - "$PL_LIST" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert any(p["name"] == "chill_mix" for p in d["playlists"])
PY

PL_TRACKS="$(curl -sf "$BASE_URL/api/playlists/tracks?name=chill_mix")"
python3 - "$PL_TRACKS" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert len(d["files"]) == 2
assert d["files"][0]["file"] == "track_alpha.wav"
assert d["files"][1]["file"] == "sub/track_beta.wav"
PY

curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "name=chill_mix&pos=0" "$BASE_URL/api/playlists/delete_track" >/dev/null
PL_TRACKS2="$(curl -sf "$BASE_URL/api/playlists/tracks?name=chill_mix")"
python3 - "$PL_TRACKS2" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert len(d["files"]) == 1
assert d["files"][0]["file"] == "sub/track_beta.wav"
PY

curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/queue/clear" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "name=chill_mix" "$BASE_URL/api/playlists/load" >/dev/null
QUEUE_PL="$(curl -sf "$BASE_URL/api/queue")"
python3 - "$QUEUE_PL" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert len(d["queue"]) == 1
assert d["queue"][0]["file"] == "sub/track_beta.wav"
PY

curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "name=chill_mix&overwrite=1" "$BASE_URL/api/playlists/save" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "name=chill_mix&replace=1" "$BASE_URL/api/playlists/load" >/dev/null
PL_STATUS="$(curl -sf "$BASE_URL/api/status")"
python3 - "$PL_STATUS" <<'PY'
import json, sys
assert json.loads(sys.argv[1])["status"]["state"] == "play"
PY
curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/stop" >/dev/null
curl -sf -X POST -H 'X-Requested-With: hackjuke' -d "name=chill_mix" "$BASE_URL/api/playlists/delete" >/dev/null
PL_AFTER_DEL="$(curl -sf "$BASE_URL/api/playlists")"
python3 - "$PL_AFTER_DEL" <<'PY'
import json, sys
assert not any(p["name"] == "chill_mix" for p in json.loads(sys.argv[1])["playlists"])
PY

BAD_PL_CODE="$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -d 'name=bad/name' "$BASE_URL/api/playlists/save")"
test "$BAD_PL_CODE" = "400"
curl -sf -X POST -H 'X-Requested-With: hackjuke' "$BASE_URL/api/queue/clear" >/dev/null

# Newline injection check must return 400
INJ_CODE="$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -d 'uri=foo%0Astop' "$BASE_URL/api/queue/add")"
test "$INJ_CODE" = "400"

echo "[e2e] Checking security headers & CSRF protections..."
python3 - "$HTTP_PORT" <<'PY'
import http.client, socket, sys

port = int(sys.argv[1])
conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
conn.request("GET", "/")
resp = conn.getresponse()
resp.read()
assert resp.status == 200
assert resp.getheader("X-Frame-Options") == "DENY"
assert resp.getheader("Referrer-Policy") == "no-referrer"
csp = resp.getheader("Content-Security-Policy") or ""
assert "frame-ancestors 'none'" in csp, csp
conn.close()

# Duplicate Host header must be rejected with 400
s = socket.create_connection(("127.0.0.1", port), timeout=5)
s.sendall(b"GET /api/status HTTP/1.1\r\nHost: 127.0.0.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n")
raw = s.recv(4096)
s.close()
assert b"400 Bad Request" in raw, raw

# Oversized and 2^32-wrapping Content-Length values must return 413
for cl in (65537, 4294967296, 4294967297):
    s = socket.create_connection(("127.0.0.1", port), timeout=5)
    req = (
        f"POST /api/stop HTTP/1.1\r\n"
        f"Host: 127.0.0.1\r\n"
        f"X-Requested-With: hackjuke\r\n"
        f"Content-Length: {cl}\r\n"
        f"Connection: close\r\n\r\n"
    ).encode("ascii")
    s.sendall(req)
    raw = s.recv(4096)
    s.close()
    assert b"413 Payload Too Large" in raw, (cl, raw)
PY

test "$(curl -s -o /dev/null -w '%{http_code}' -X POST "$BASE_URL/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'Sec-Fetch-Site: cross-site' "$BASE_URL/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'Origin: null' "$BASE_URL/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'Origin: http://evil.example' "$BASE_URL/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'Sec-Fetch-Site: same-origin' -H "Origin: http://127.0.0.1:$HTTP_PORT" "$BASE_URL/api/stop")" = "200"

echo "[e2e] Checking clean SIGTERM shutdown..."
kill -TERM "$HJ_PID"
wait "$HJ_PID"
HJ_EXIT=$?
HJ_PID=""
test "$HJ_EXIT" -eq 0

echo "[e2e] Checking custom -c theme file..."
THEME_FILE="$TMPDIR_E2E/custom.css"
cat > "$THEME_FILE" <<'EOF'
:root {
  --accent: #ff00aa;
}
EOF
THEME_PORT=18081
"$HACKJUKE_BIN" -b 127.0.0.1 -p "$THEME_PORT" -H 127.0.0.1 -P "$MPD_PORT" -c "$THEME_FILE" -t 2 >"$TMPDIR_E2E/hj_theme.log" 2>&1 &
HJ_PID=$!
for _ in $(seq 1 40); do
    if curl -sf "http://127.0.0.1:$THEME_PORT/theme.css" >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done
FETCHED_THEME="$TMPDIR_E2E/fetched_theme.css"
curl -sf "http://127.0.0.1:$THEME_PORT/theme.css" > "$FETCHED_THEME"
cmp -s "$THEME_FILE" "$FETCHED_THEME"
kill -TERM "$HJ_PID"
wait "$HJ_PID"
HJ_PID=""

if "$HACKJUKE_BIN" -c "$TMPDIR_E2E/does_not_exist.css" >/dev/null 2>&1; then
    echo "Expected non-zero exit for missing theme file" >&2
    exit 1
fi

echo "[e2e] Checking spectator mode (-L / -X)..."
SPEC_PORT=18082
"$HACKJUKE_BIN" -b 127.0.0.1 -p "$SPEC_PORT" -H 127.0.0.1 -P "$MPD_PORT" -L 192.168.1.0/24 -X 127.0.0.1 -t 2 >"$TMPDIR_E2E/hj_spec.log" 2>&1 &
HJ_PID=$!
for _ in $(seq 1 40); do
    if curl -sf "http://127.0.0.1:$SPEC_PORT/api/status" >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done

SPEC_BASE="http://127.0.0.1:$SPEC_PORT"

# Outside client via trusted proxy -> spectator mode
EXT_STATUS="$(curl -sf -H 'X-Forwarded-For: 203.0.113.5' "$SPEC_BASE/api/status")"
python3 - "$EXT_STATUS" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
assert d["ok"] is True
assert d["can_control"] is False
PY
test "$(curl -s -o /dev/null -w '%{http_code}' -H 'X-Forwarded-For: 203.0.113.5' "$SPEC_BASE/api/queue")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' -H 'X-Forwarded-For: 203.0.113.5' "$SPEC_BASE/api/browse?path=")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' -H 'X-Forwarded-For: 203.0.113.5' "$SPEC_BASE/api/playlists")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 203.0.113.5' "$SPEC_BASE/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 203.0.113.5' "$SPEC_BASE/api/queue/clear")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 203.0.113.5' "$SPEC_BASE/api/update")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 203.0.113.5' -d 'name=x' "$SPEC_BASE/api/playlists/save")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 203.0.113.5' -d 'name=x' "$SPEC_BASE/api/playlists/load")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 203.0.113.5' -d 'name=x' "$SPEC_BASE/api/playlists/delete")" = "403"

# Spoofed leftmost XFF from external client -> still 403
SPOOF_STATUS="$(curl -sf -H 'X-Forwarded-For: 192.168.1.50, 203.0.113.5' "$SPEC_BASE/api/status")"
python3 - "$SPOOF_STATUS" <<'PY'
import json, sys
assert json.loads(sys.argv[1])["can_control"] is False
PY
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 192.168.1.50, 203.0.113.5' "$SPEC_BASE/api/stop")" = "403"

# LAN client via trusted proxy -> allowed
LAN_STATUS="$(curl -sf -H 'X-Forwarded-For: 192.168.1.50' "$SPEC_BASE/api/status")"
python3 - "$LAN_STATUS" <<'PY'
import json, sys
assert json.loads(sys.argv[1])["can_control"] is True
PY
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 192.168.1.50' "$SPEC_BASE/api/stop")" = "200"

# Agreeing X-Forwarded-For and X-Real-IP -> allowed
AGREE_STATUS="$(curl -sf -H 'X-Forwarded-For: 192.168.1.50' -H 'X-Real-IP: 192.168.1.50' "$SPEC_BASE/api/status")"
python3 - "$AGREE_STATUS" <<'PY'
import json, sys
assert json.loads(sys.argv[1])["can_control"] is True
PY
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 192.168.1.50' -H 'X-Real-IP: 192.168.1.50' "$SPEC_BASE/api/stop")" = "200"

# Conflicting X-Forwarded-For and X-Real-IP -> fail closed (403)
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 192.168.1.50' -H 'X-Real-IP: 203.0.113.5' "$SPEC_BASE/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 203.0.113.5' -H 'X-Real-IP: 192.168.1.50' "$SPEC_BASE/api/stop")" = "403"

# Trusted proxy omitting forwarding headers -> fail closed (403)
MISSING_STATUS="$(curl -sf "$SPEC_BASE/api/status")"
python3 - "$MISSING_STATUS" <<'PY'
import json, sys
assert json.loads(sys.argv[1])["can_control"] is False
PY
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' "$SPEC_BASE/api/stop")" = "403"

# Oversized XFF followed by a second valid XFF header -> latched invalid (403)
LONG_XFF="$(python3 -c 'print(", ".join(["192.0.2.1"] * 60))')"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H "X-Forwarded-For: $LONG_XFF" -H 'X-Forwarded-For: 192.168.1.50' "$SPEC_BASE/api/stop")" = "403"

# Duplicate X-Real-IP or oversized X-Real-IP followed by valid X-Real-IP -> fail closed (403)
LONG_XRI="$(python3 -c 'print("1" * 200)')"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Real-IP: 203.0.113.5' -H 'X-Real-IP: 192.168.1.50' "$SPEC_BASE/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H "X-Real-IP: $LONG_XRI" -H 'X-Real-IP: 192.168.1.50' "$SPEC_BASE/api/stop")" = "403"

kill -TERM "$HJ_PID"
wait "$HJ_PID"
HJ_PID=""

# Trusted proxy inside allow_control CIDR omitting headers -> still fails closed (403)
SELFPROXY_PORT=18084
"$HACKJUKE_BIN" -b 127.0.0.1 -p "$SELFPROXY_PORT" -H 127.0.0.1 -P "$MPD_PORT" -L 127.0.0.1 -X 127.0.0.1 -t 2 >"$TMPDIR_E2E/hj_selfproxy.log" 2>&1 &
HJ_PID=$!
for _ in $(seq 1 40); do
    if curl -sf "http://127.0.0.1:$SELFPROXY_PORT/api/status" >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' "http://127.0.0.1:$SELFPROXY_PORT/api/stop")" = "403"
kill -TERM "$HJ_PID"
wait "$HJ_PID"
HJ_PID=""

# Without -X, proxy headers must be ignored even from localhost
NOTRUST_PORT=18083
"$HACKJUKE_BIN" -b 127.0.0.1 -p "$NOTRUST_PORT" -H 127.0.0.1 -P "$MPD_PORT" -L 10.0.0.0/8 -t 2 >"$TMPDIR_E2E/hj_notrust.log" 2>&1 &
HJ_PID=$!
for _ in $(seq 1 40); do
    if curl -sf "http://127.0.0.1:$NOTRUST_PORT/api/status" >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done
NOTRUST_STATUS="$(curl -sf -H 'X-Forwarded-For: 10.0.0.5' "http://127.0.0.1:$NOTRUST_PORT/api/status")"
python3 - "$NOTRUST_STATUS" <<'PY'
import json, sys
assert json.loads(sys.argv[1])["can_control"] is False
PY
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H 'X-Requested-With: hackjuke' -H 'X-Forwarded-For: 10.0.0.5' "http://127.0.0.1:$NOTRUST_PORT/api/stop")" = "403"
kill -TERM "$HJ_PID"
wait "$HJ_PID"
HJ_PID=""

echo "[e2e] Checking -A Host allowlist (DNS rebinding guard)..."
HOST_PORT=18085
"$HACKJUKE_BIN" -b 127.0.0.1 -p "$HOST_PORT" -H 127.0.0.1 -P "$MPD_PORT" -A 127.0.0.1 -A jukebox.local -t 2 >"$TMPDIR_E2E/hj_host.log" 2>&1 &
HJ_PID=$!
for _ in $(seq 1 40); do
    if curl -sf "http://127.0.0.1:$HOST_PORT/api/status" >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done
HOST_BASE="http://127.0.0.1:$HOST_PORT"
test "$(curl -s -o /dev/null -w '%{http_code}' -H "Host: evil.example:$HOST_PORT" "$HOST_BASE/api/status")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H "Host: evil.example:$HOST_PORT" -H 'X-Requested-With: hackjuke' "$HOST_BASE/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -H "Host: 127.0.0.1:$HOST_PORT" "$HOST_BASE/api/status")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' -H "Host: jukebox.local:$HOST_PORT" "$HOST_BASE/api/status")" = "200"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H "Host: jukebox.local:$HOST_PORT" -H 'Origin: http://evil.example' -H 'X-Requested-With: hackjuke' "$HOST_BASE/api/stop")" = "403"
test "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H "Host: jukebox.local:$HOST_PORT" -H "Origin: http://jukebox.local:$HOST_PORT" -H 'X-Requested-With: hackjuke' "$HOST_BASE/api/stop")" = "200"
kill -TERM "$HJ_PID"
wait "$HJ_PID"
HJ_PID=""

echo "[e2e] Checking Slowloris deadline & prompt shutdown..."
SLOW_PORT=18086
"$HACKJUKE_BIN" -b 127.0.0.1 -p "$SLOW_PORT" -H 127.0.0.1 -P "$MPD_PORT" -t 2 >"$TMPDIR_E2E/hj_slow.log" 2>&1 &
HJ_PID=$!
for _ in $(seq 1 40); do
    if curl -sf "http://127.0.0.1:$SLOW_PORT/api/status" >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done

python3 - "$SLOW_PORT" <<'PY'
import select, socket, sys, time

port = int(sys.argv[1])

def run_slow_client(initial_bytes, trickle_byte):
    s = socket.create_connection(("127.0.0.1", port), timeout=10)
    s.setblocking(False)
    s.sendall(initial_bytes)
    start = time.monotonic()
    resp = b""
    deadline = start + 8.0
    next_send = start + 0.4
    while time.monotonic() < deadline:
        r, _, _ = select.select([s], [], [], 0.1)
        if r:
            chunk = s.recv(4096)
            if not chunk:
                break
            resp += chunk
        now = time.monotonic()
        if now >= next_send:
            try:
                s.sendall(trickle_byte)
            except OSError:
                pass
            next_send = now + 0.4
    elapsed = time.monotonic() - start
    s.close()
    return resp, elapsed

# Pin both workers with slow header trickling; both must time out around 5s
import concurrent.futures
hdr_init = b"GET /api/status HTTP/1.1\r\nHost: 127.0.0.1\r\n"
with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
    futs = [pool.submit(run_slow_client, hdr_init, b"X-Pad: a\r\n") for _ in range(2)]
    for fut in futs:
        resp, elapsed = fut.result()
        assert b"408 Request Timeout" in resp, (resp, elapsed)
        assert elapsed < 7.5, elapsed

# Normal request succeeds immediately once workers are freed
s = socket.create_connection(("127.0.0.1", port), timeout=5)
s.sendall(b"GET /api/status HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n")
ok_resp = b""
while True:
    chunk = s.recv(4096)
    if not chunk:
        break
    ok_resp += chunk
s.close()
assert b"200 OK" in ok_resp, ok_resp

# Slow body trickle must also hit the shared 5s read deadline
body_init = (
    b"POST /api/stop HTTP/1.1\r\n"
    b"Host: 127.0.0.1\r\n"
    b"X-Requested-With: hackjuke\r\n"
    b"Content-Length: 100\r\n\r\n"
)
resp, elapsed = run_slow_client(body_init, b"a")
assert b"408 Request Timeout" in resp, (resp, elapsed)
assert elapsed < 7.5, elapsed
PY

# Held incomplete connection must not delay SIGTERM shutdown
python3 - "$SLOW_PORT" "$HJ_PID" <<'PY'
import os, signal, socket, sys, time

port = int(sys.argv[1])
pid = int(sys.argv[2])
s = socket.create_connection(("127.0.0.1", port), timeout=3)
s.sendall(b"GET / HTTP/1.1\r\n")
t0 = time.monotonic()
os.kill(pid, signal.SIGTERM)
try:
    data = s.recv(1024)
    assert data == b"", data
except ConnectionResetError:
    pass
elapsed = time.monotonic() - t0
s.close()
assert elapsed < 2.0, elapsed
PY
wait "$HJ_PID"
HJ_EXIT=$?
HJ_PID=""
test "$HJ_EXIT" -eq 0

if "$HACKJUKE_BIN" -L "not-a-cidr" >/dev/null 2>&1; then
    echo "Expected non-zero exit for invalid -L CIDR" >&2
    exit 1
fi
if "$HACKJUKE_BIN" -A "bad/host" >/dev/null 2>&1; then
    echo "Expected non-zero exit for invalid -A host" >&2
    exit 1
fi

echo "All E2E tests passed!"
