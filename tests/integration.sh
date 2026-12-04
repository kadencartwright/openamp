#!/usr/bin/env bash
# Hardware-free end-to-end test: jackd (dummy driver) + openamp-engine (JACK
# backend) + openamp-control, driven over HTTP like the UI does.
#
# Covers: JACK client + regex autoconnect, hotplug autoconnect, MIDI input to a
# mapping, host buffer-size change -> automatic rebuild, RT allocation count,
# control-service security checks, engine restart -> session restore.
#
# Usage (dev shell):  ENGINE_BIN=engine/build CONTROL="node web/src/server/main.ts" \
#                     GRAPHS=engine/graphs tests/integration.sh
set -euo pipefail

ENGINE_BIN=${ENGINE_BIN:?dir with openamp-engine}
CONTROL=${CONTROL:?command that starts openamp-control}
GRAPHS=${GRAPHS:?rig templates dir}
PORT=${PORT:-18585}
work=$(mktemp -d)
export JACK_DEFAULT_SERVER="oa$$"
export JACK_NO_AUDIO_RESERVATION=1
pids=()
cleanup() {
  for p in "${pids[@]}"; do kill "$p" 2>/dev/null || true; done
  wait 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

fail() { echo "FAIL: $*" >&2; for f in "$work"/*.log; do echo "--- $f"; tail -20 "$f"; done >&2; exit 1; }
step() { echo "== $*"; }

api() { curl -fsS "http://127.0.0.1:$PORT$1"; }
rpc() {
  curl -sS -H 'x-openamp: 1' -H 'content-type: application/json' --data "$1" "http://127.0.0.1:$PORT/api/rpc"
}
state() { api /api/state | python3 -c "import json,sys; s=json.load(sys.stdin); print($1)"; }
ctl() { "$ENGINE_BIN/openamp-ctl" --socket "$work/e.sock" "$@"; }
tele() { ctl telemetry | python3 -c "import json,sys; t=json.load(sys.stdin); print($1)"; }
waitfor() { # waitfor SECONDS CMD...
  local t=$1; shift
  for _ in $(seq $((t * 10))); do "$@" >/dev/null 2>&1 && return 0; sleep 0.1; done
  return 1
}

step "start jackd (dummy, 48 kHz / 64)"
jackd --no-realtime -d dummy -r 48000 -p 64 -C 2 -P 2 >"$work/jackd.log" 2>&1 &
pids+=($!)
waitfor 10 jack_lsp || fail "jackd did not start"

start_engine() {
  "$ENGINE_BIN/openamp-engine" --backend jack --no-mlock --socket "$work/e.sock" \
    --connect-in '~system:capture_1$' --connect-out 'system:playback_1,~system:playback_2$' \
    --connect-midi '~midiseq:out' >>"$work/engine.log" 2>&1 &
  engine_pid=$!
  pids+=($engine_pid)
  waitfor 10 test -S "$work/e.sock" || fail "engine socket missing"
}
step "start engine"
start_engine
waitfor 5 sh -c "jack_lsp -c | grep -A1 '^system:capture_1' | grep -q openamp:in_1" || fail "capture_1 not autoconnected"
jack_lsp -c | grep -A2 '^openamp:out_2' | grep -q system:playback_2 || fail "out_2 not autoconnected (regex)"

step "start control service"
$CONTROL --engine-socket "$work/e.sock" --state-dir "$work/state" --port "$PORT" \
  --graphs-dir "$GRAPHS" --ui-dir "$work/no-ui" >"$work/control.log" 2>&1 &
pids+=($!)
waitfor 15 curl -fsS "http://127.0.0.1:$PORT/healthz" || fail "control service not up"
waitfor 10 sh -c "curl -fsS http://127.0.0.1:$PORT/api/state | grep -q '\"id\":\"amp\"'" || fail "default rig not loaded"
[ "$(state "s['engine']['connected']")" = True ] || fail "control not connected to engine"

step "security: CSRF header, foreign Host, foreign Origin"
code=$(curl -s -o /dev/null -w '%{http_code}' -H 'content-type: application/json' --data '{"_tag":"Mute","on":true}' "http://127.0.0.1:$PORT/api/rpc")
[ "$code" = 403 ] || fail "write without X-OpenAMP accepted ($code)"
code=$(curl -s -o /dev/null -w '%{http_code}' -H 'Host: evil.example' "http://127.0.0.1:$PORT/api/state")
[ "$code" = 421 ] || fail "foreign Host accepted ($code)"
code=$(curl -s -o /dev/null -w '%{http_code}' -H 'x-openamp: 1' -H 'Origin: http://evil.example' --data '{}' "http://127.0.0.1:$PORT/api/rpc")
[ "$code" = 403 ] || fail "foreign Origin accepted ($code)"

step "chain edit + param via control service"
rpc '{"_tag":"InsertNode","type":"gain","after":"amp"}' | grep -q '"ok":true' || fail "insert"
rpc '{"_tag":"SetParam","node":"gain","param":"gain_db","value":-6}' | grep -q '"ok":true' || fail "set_param"
[ "$(state "[p['value'] for n in s['graph']['nodes'] if n['id']=='gain' for p in n['params'] if p['id']=='gain_db'][0]")" = "-6.0" ] ||
  [ "$(state "[p['value'] for n in s['graph']['nodes'] if n['id']=='gain' for p in n['params'] if p['id']=='gain_db'][0]")" = "-6" ] ||
  fail "param not applied"

step "several loads / switches as one step (capture picker)"
# A bad block anywhere rejects the whole request before anything changes.
rpc '{"_tag":"AssignAssets","assets":[],"bypass":[{"node":"gain","bypass":true},{"node":"nope","bypass":true}]}' |
  grep -q '"ok":false' || fail "AssignAssets accepted an unknown block"
[ "$(state "[n['bypass'] for n in s['graph']['nodes'] if n['id']=='gain'][0]")" = "False" ] || fail "rejected AssignAssets changed the rig"
# A bad item on a real block is caught before anything changes too.
rpc '{"_tag":"AssignAssets","assets":[{"node":"amp","item":"no-such-item"}],"bypass":[{"node":"gain","bypass":true}]}' |
  grep -q '"ok":false' || fail "AssignAssets accepted an unknown library item"
[ "$(state "[n['bypass'] for n in s['graph']['nodes'] if n['id']=='gain'][0]")" = "False" ] || fail "rejected AssignAssets (bad item) changed the rig"
# Scene B remembers gain as on; switching it here holds in every scene.
rpc '{"_tag":"StoreScene","index":1}' | grep -q '"ok":true' || fail "store scene B"
rpc '{"_tag":"AssignAssets","assets":[],"bypass":[{"node":"gain","bypass":true}]}' | grep -q '"ok":true' || fail "AssignAssets"
[ "$(state "[n['bypass'] for n in s['graph']['nodes'] if n['id']=='gain'][0]")" = "True" ] || fail "AssignAssets bypass not applied"
[ "$(state "[sc['bypass'].get('gain') for sc in s['preset']['scenes']][1]")" = "True" ] || fail "AssignAssets switch not written into scene B"
rpc '{"_tag":"SelectScene","index":1}' | grep -q '"ok":true' || fail "select scene B"
[ "$(state "[n['bypass'] for n in s['graph']['nodes'] if n['id']=='gain'][0]")" = "True" ] || fail "scene change undid the AssignAssets switch"
rpc '{"_tag":"SelectScene","index":0}' | grep -q '"ok":true' || fail "select scene A"
rpc '{"_tag":"SetBypass","node":"gain","bypass":false}' | grep -q '"ok":true' || fail "re-enable gain"
rpc '{"_tag":"SetFavourite","id":"no-such-item","on":true}' | grep -q '"ok":false' || fail "favourite of a missing item"

step "tuner on -> telemetry carries a reading and the user's mute is untouched; off -> gone"
rpc '{"_tag":"Tuner","on":true}' | grep -q '"ok":true' || fail "tuner on"
waitfor 5 sh -c "[ \"\$(\"$ENGINE_BIN/openamp-ctl\" --socket \"$work/e.sock\" telemetry | python3 -c 'import json,sys; t=json.load(sys.stdin); print(t.get(\"tuner\",{}).get(\"muting\") is True and t[\"muted\"] is False)')\" = True ]" ||
  fail "no tuner reading in telemetry"
rpc '{"_tag":"Tuner","on":false}' | grep -q '"ok":true' || fail "tuner off"
waitfor 5 sh -c "[ \"\$(\"$ENGINE_BIN/openamp-ctl\" --socket \"$work/e.sock\" telemetry | python3 -c 'import json,sys; print(\"tuner\" in json.load(sys.stdin))')\" = False ]" ||
  fail "tuner still reported after off"

step "MIDI: note 60 -> scene B (jack_midiseq appears later: hotplug autoconnect)"
rpc '{"_tag":"MidiAdd","mapping":{"id":"m1","message":"note","channel":0,"number":60,"target":{"kind":"scene","index":1}}}' |
  grep -q '"ok":true' || fail "midi add"
jack_midiseq midiseq 12000 0 60 1200 >"$work/midiseq.log" 2>&1 &
pids+=($!)
waitfor 10 sh -c "[ \"\$(curl -fsS http://127.0.0.1:$PORT/api/state | python3 -c 'import json,sys; print(json.load(sys.stdin)[\"preset\"][\"scene\"])')\" = 1 ]" ||
  fail "MIDI note did not select scene B"

step "host buffer change 64 -> 32 -> automatic rebuild"
jack_bufsize 32 >/dev/null
waitfor 10 sh -c "[ \"\$('$ENGINE_BIN/openamp-ctl' --socket '$work/e.sock' telemetry | python3 -c 'import json,sys; t=json.load(sys.stdin); print(t[\"block_size\"], t[\"host_block\"], t[\"state\"])')\" = '32 32 running' ]" ||
  fail "engine did not rebuild for 32-frame buffers: $(tele "t['block_size'], t['host_block'], t['state'], t['bad_block_sizes']")"
b1=$(tele "t['bad_block_sizes']"); sleep 0.5; b2=$(tele "t['bad_block_sizes']")
[ "$b1" = "$b2" ] || fail "still rejecting blocks after rebuild ($b1 -> $b2)"
jack_bufsize 128 >/dev/null   # a multiple of 32: served by sub-blocking, no rebuild needed
sleep 0.5
[ "$(tele "t['host_block']")" = 128 ] || fail "host block not 128"

step "RT safety counters"
[ "$(tele "t['rt_allocations']")" = 0 ] || fail "allocations on the audio thread"
[ "$(tele "t['callbacks'] > 100")" = True ] || fail "engine not being called"

step "engine restart -> control restores the session"
kill "$engine_pid"; wait "$engine_pid" 2>/dev/null || true
waitfor 10 sh -c "[ \"\$(curl -fsS http://127.0.0.1:$PORT/api/state | python3 -c 'import json,sys; print(json.load(sys.stdin)[\"engine\"][\"connected\"])')\" = False ]" ||
  fail "control did not notice the engine going away"
start_engine
waitfor 15 sh -c "[ \"\$(curl -fsS http://127.0.0.1:$PORT/api/state | python3 -c 'import json,sys; print(json.load(sys.stdin)[\"engine\"][\"connected\"])')\" = True ]" ||
  fail "control did not reconnect"
waitfor 15 sh -c "'$ENGINE_BIN/openamp-ctl' --socket '$work/e.sock' get_graph | grep -q '\"id\": \"gain\"'" ||
  fail "session (with the inserted gain block) not restored into the fresh engine"

echo "PASS: integration (jackd dummy + engine + control)"
