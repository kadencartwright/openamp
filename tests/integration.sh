#!/usr/bin/env bash
# Hardware-free end-to-end test: jackd (dummy driver) + openamp-engine (JACK
# backend) + openamp-control, driven over HTTP like the UI does.
#
# Covers: JACK client + regex autoconnect, hotplug autoconnect, MIDI input to a
# mapping, host buffer-size change -> automatic rebuild, RT allocation count,
# control-service security checks, engine restart -> session restore,
# remembered routing (re-routing, an unplugged client, a restart), keys mode
# (the Sunday P&W Keys rig played from MIDI, its piano from an SFZ in sfizz,
# then back to the guitar rig).
# Keys mode needs the mda, setBfree and sfizz LV2 plugins on LV2_PATH; set
# KEYS_REQUIRED=1 to fail rather than skip without them.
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
  # JACK clients first (newest first), jackd (pids[0]) last: a client whose
  # server dies under it can hang in libjack. Anything still alive after 5 s
  # is killed outright.
  local i
  for ((i = ${#pids[@]} - 1; i >= 1; i--)); do kill "${pids[i]}" 2>/dev/null || true; done
  for _ in $(seq 20); do
    local alive=0
    for ((i = 1; i < ${#pids[@]}; i++)); do kill -0 "${pids[i]}" 2>/dev/null && alive=1; done
    [ $alive = 0 ] && break
    sleep 0.1
  done
  [ ${#pids[@]} -gt 0 ] && kill "${pids[0]}" 2>/dev/null
  for _ in $(seq 50); do
    local alive=0
    for p in "${pids[@]}"; do kill -0 "$p" 2>/dev/null && alive=1; done
    [ $alive = 0 ] && break
    sleep 0.1
  done
  for p in "${pids[@]}"; do kill -9 "$p" 2>/dev/null || true; done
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
# The ports PORT is connected to, one per line.
conns() { jack_lsp -c | awk -v p="$1" '/^[^ \t]/ { cur = $0; next } cur == p { sub(/^[ \t]+/, ""); print }'; }
# What the engine remembers for one of its ports, as JSON (null if nothing).
routing() {
  python3 -c "import json,sys; print(json.dumps(json.load(open(sys.argv[1]))['ports'].get(sys.argv[2])))" \
    "$work/routing.json" "$1" 2>/dev/null
}
export -f conns routing
export work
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
    --connect-midi '~midiseq:out,@hardware' --routing-file "$work/routing.json" >>"$work/engine.log" 2>&1 &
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
  --graphs-dir "$GRAPHS" --ui-dir "$work/no-ui" --sfz-dir "$work/sfz" >"$work/control.log" 2>&1 &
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

step "keys mode: Sunday P&W Keys played from MIDI, then back to the guitar rig as it was"
if [ "$(state "any(i['uri'].endswith('mda/Piano') for i in s['instruments'])")" = True ]; then
  rpc '{"_tag":"MidiRemove","id":"m1"}' | grep -q '"ok":true' || fail "midi remove"
  rpc '{"_tag":"SetMode","mode":"keys"}' | grep -q '"ok":true' || fail "switch to keys: $(rpc '{"_tag":"SetMode","mode":"keys"}')"
  keys_saved() { [ "$(state "s['preset']['mode'], s['preset']['name'], s['preset']['id'] is not None")" = 'keys Sunday P&W Keys True' ]; }
  waitfor 5 keys_saved || fail "keys rig not loaded and saved: $(state "s['preset']['mode'], s['preset']['name'], s['preset']['id']")"
  # Keys asks the server for 256-frame periods; Guitar later restores 128.
  host_is() { [ "$(tele "t['host_block']")" = "$1" ]; }
  waitfor 5 host_is 256 || fail "keys mode did not get a 256 buffer: $(tele "t['host_block']")"
  [ "$(state "[p['mode'] for p in s['presets'] if p['name'] == 'Sunday P&W Keys']")" = "['keys']" ] || fail "keys preset not listed"
  # jack_midiseq plays middle C every 250 ms: the piano (scene PNO) sounds.
  waitfor 10 sh -c "[ \"\$('$ENGINE_BIN/openamp-ctl' --socket '$work/e.sock' telemetry | python3 -c 'import json,sys; t=json.load(sys.stdin); print(max(t[\"nodes\"][\"piano\"][\"peaks\"]) > 1e-3 and max(t[\"outputs\"][0][\"peak\"], 0) > 1e-3)')\" = True ]" ||
    fail "the piano did not play from MIDI: $(tele "t['nodes'].get('piano'), t['outputs']")"
  rpc '{"_tag":"SelectScene","index":3}' | grep -q '"ok":true' || fail "organ scene"
  waitfor 10 sh -c "[ \"\$('$ENGINE_BIN/openamp-ctl' --socket '$work/e.sock' telemetry | python3 -c 'import json,sys; t=json.load(sys.stdin); print(max(t[\"nodes\"][\"organ\"][\"peaks\"]) > 1e-3)')\" = True ]" ||
    fail "the organ (setBfree, LV2 worker) did not play: $(tele "t['nodes'].get('organ')")"
  [ "$(tele "t['rt_allocations']")" = 0 ] || fail "allocations on the audio thread in keys mode"
  [ "$(tele "t['nodes']['organ']['dsp_peak_us'] > 0 and t['nodes']['organ']['overruns'] >= 0")" = True ] ||
    fail "no per-block DSP time for the organ: $(tele "t['nodes'].get('organ')")"
  if [ "$(state "any(i['uri'] == 'http://sfztools.github.io/sfizz' for i in s['instruments'])")" = True ]; then
    # An SFZ named like the Salamander grand appears in the SFZ folder: a new
    # rig from the template plays it in sfizz instead of mda Piano.
    mkdir -p "$work/sfz/Salamander/samples"
    python3 -c 'import math,struct,sys,wave
w=wave.open(sys.argv[1],"wb"); w.setnchannels(1); w.setsampwidth(2); w.setframerate(48000)
w.writeframes(b"".join(struct.pack("<h",int(12000*math.sin(2*math.pi*261.63*i/48000))) for i in range(48000)))' \
      "$work/sfz/Salamander/samples/c4.wav"
    printf '<region> sample=samples/c4.wav pitch_keycenter=60 loop_mode=one_shot\n' >"$work/sfz/Salamander/SalamanderGrandPiano-V3+20200602.sfz"
    rpc '{"_tag":"ScanSfz"}' | grep -q '"ok":true' || fail "ScanSfz"
    [ "$(state "[f['name'] for f in s['sfz']['files']]")" = "['Salamander Grand Piano V3']" ] || fail "SFZ not found: $(state "s['sfz']")"
    tid=$(state "[t['id'] for t in s['templates'] if t['mode'] == 'keys'][0]")
    rpc "{\"_tag\":\"NewPreset\",\"template\":\"$tid\",\"name\":\"Keys SFZ\"}" | grep -q '"ok":true' || fail "new keys rig"
    sfz_piano() { [ "$(state "[(n['info'].get('file') or '').endswith('V3+20200602.sfz') and n['info'].get('file_found') for n in s['graph']['nodes'] if n['id'] == 'piano']")" = "[True]" ]; }
    waitfor 5 sfz_piano || fail "the template did not take the SFZ piano: $(state "[n for n in s['graph']['nodes'] if n['id'] == 'piano']")"
    waitfor 10 sh -c "[ \"\$('$ENGINE_BIN/openamp-ctl' --socket '$work/e.sock' telemetry | python3 -c 'import json,sys; t=json.load(sys.stdin); print(max(t[\"nodes\"][\"piano\"][\"peaks\"]) > 1e-3)')\" = True ]" ||
      fail "the SFZ piano (sfizz) did not play from MIDI: $(tele "t['nodes'].get('piano')")"
    [ "$(tele "t['rt_allocations']")" = 0 ] || fail "allocations on the audio thread with sfizz"
  elif [ "${KEYS_REQUIRED:-0}" = 1 ]; then
    fail "sfizz not on LV2_PATH"
  fi
  rpc '{"_tag":"SetMode","mode":"guitar"}' | grep -q '"ok":true' || fail "switch to guitar"
  guitar_back() { [ "$(state "s['preset']['mode'], any(n['id'] == 'gain' for n in s['graph']['nodes'])")" = 'guitar True' ]; }
  waitfor 5 guitar_back ||
    fail "the guitar rig (with its inserted gain block) did not come back: $(state "s['preset']")"
  waitfor 5 host_is 128 || fail "guitar mode did not restore the 128 buffer: $(tele "t['host_block']")"
elif [ "${KEYS_REQUIRED:-0}" = 1 ]; then
  fail "no LV2 instruments (mda Piano) on LV2_PATH"
else
  echo "   (skipped: no LV2 instruments on LV2_PATH)"
fi

step "routing memory: re-route out_2; route in_2 from a client that then goes away"
waitfor 5 bash -c '[ "$(routing out_2)" = "[\"system:playback_2\"]" ]' ||
  fail "default routing not remembered: $(cat "$work/routing.json" 2>&1)"
jack_disconnect openamp:out_2 system:playback_2
jack_connect openamp:out_2 system:playback_1
jack_metro -n metro -b 120 >"$work/metro.log" 2>&1 &
metro_pid=$!
pids+=($metro_pid)
waitfor 5 sh -c "jack_lsp | grep -q '^metro:'" || fail "jack_metro did not start"
metro_port=$(jack_lsp | grep '^metro:' | head -1)
export metro_port
jack_connect "$metro_port" openamp:in_2
waitfor 5 bash -c '[ "$(routing in_2)" = "[\"$metro_port\"]" ]' || fail "in_2 <- $metro_port not remembered: $(routing in_2)"
[ "$(routing out_2)" = '["system:playback_1"]' ] || fail "re-routed out_2 not remembered: $(routing out_2)"
kill "$metro_pid"; wait "$metro_pid" 2>/dev/null || true
sleep 1.5
[ "$(routing in_2)" = "[\"$metro_port\"]" ] || fail "a client going away made the engine forget it: $(routing in_2)"

step "engine restart -> control restores the session"
kill "$engine_pid"; wait "$engine_pid" 2>/dev/null || true
waitfor 10 sh -c "[ \"\$(curl -fsS http://127.0.0.1:$PORT/api/state | python3 -c 'import json,sys; print(json.load(sys.stdin)[\"engine\"][\"connected\"])')\" = False ]" ||
  fail "control did not notice the engine going away"
start_engine
waitfor 15 sh -c "[ \"\$(curl -fsS http://127.0.0.1:$PORT/api/state | python3 -c 'import json,sys; print(json.load(sys.stdin)[\"engine\"][\"connected\"])')\" = True ]" ||
  fail "control did not reconnect"
waitfor 15 sh -c "'$ENGINE_BIN/openamp-ctl' --socket '$work/e.sock' get_graph | grep -q '\"id\": \"gain\"'" ||
  fail "session (with the inserted gain block) not restored into the fresh engine"

step "engine restart -> remembered routing, not the configured default"
waitfor 5 bash -c 'conns openamp:out_2 | grep -qx system:playback_1' || fail "out_2 not restored to playback_1: $(conns openamp:out_2)"
conns openamp:out_2 | grep -qx system:playback_2 && fail "out_2 went back to its configured default"
conns openamp:in_1 | grep -qx system:capture_1 || fail "in_1 lost its (remembered default) source"
jack_metro -n metro -b 120 >"$work/metro.log" 2>&1 &
pids+=($!)
waitfor 5 bash -c 'conns openamp:in_2 | grep -qxF "$metro_port"' || fail "remembered client not reconnected when it came back"

echo "PASS: integration (jackd dummy + engine + control)"
