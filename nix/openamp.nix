{
  lib,
  stdenv,
  writeShellApplication,
  symlinkJoin,
  pipewire,
  coreutils,
  python3,
  openamp-engine,
  openamp-web,
}:

# `openamp`: one command that runs the engine (JACK via PipeWire, or the
# virtual backend) and the control service + UI, for `nix run` and desktop
# use. The NixOS module runs the same two programs as systemd user services.
let
  pwJack = lib.optionalString stdenv.hostPlatform.isLinux "${pipewire.jack}/lib";
  launcher = writeShellApplication {
    name = "openamp";
    runtimeInputs = [
      coreutils
      openamp-engine
      openamp-web
    ];
    text = ''
      usage() {
        cat <<'USAGE'
      openamp [options] [-- control-service options]

        --virtual            no audio hardware: synthetic guitar in, nothing out
        --input 1|2          Scarlett input carrying the guitar (default 1)
        --no-autoconnect     leave JACK/PipeWire routing to you (qpwgraph, I/O tab)
        --connect-in SPEC    engine in_1 source (JACK port or ~regex)
        --connect-out A,B    engine out_1,out_2 destinations
        --block N            32, 64 (default) or 128 frames; also requests this
                             PipeWire quantum for the engine only
        --rate HZ            sample rate to request (default 48000)
        --port N             UI port on 127.0.0.1 (default 8484)
        --graph FILE         start the engine with this graph instead of the last session

      Then open http://localhost:8484 (fullscreen: F11, or chromium --app=... --start-fullscreen).
      USAGE
      }
      backend=jack input=1 auto=1 block=64 rate=48000 port=8484 graph="" cin="" cout=""
      while [ $# -gt 0 ]; do
        case "$1" in
          --virtual) backend=virtual ;;
          --input) input=$2; shift ;;
          --no-autoconnect) auto=0 ;;
          --connect-in) cin=$2; shift ;;
          --connect-out) cout=$2; shift ;;
          --block) block=$2; shift ;;
          --rate) rate=$2; shift ;;
          --port) port=$2; shift ;;
          --graph) graph=$2; shift ;;
          -h|--help) usage; exit 0 ;;
          --) shift; break ;;
          *) echo "openamp: unknown option $1" >&2; usage >&2; exit 2 ;;
        esac
        shift
      done

      run="''${XDG_RUNTIME_DIR:-/tmp/openamp-$(id -u)}/openamp"
      mkdir -p "$run" && chmod 0700 "$run"
      sock="$run/engine.sock"
      args=(--socket "$sock" --block "$block")
      [ -n "$graph" ] && args+=(--graph "$graph")
      if [ "$backend" = virtual ]; then
        args+=(--backend virtual --virtual-source guitar --rate "$rate" --buffer "$block")
      else
        args+=(--backend jack)
        if [ "$auto" = 1 ]; then
          if [ "$input" = 2 ]; then def_in='~Scarlett.*:capture_(FR|AUX1)$'; else def_in='~Scarlett.*:capture_(FL|AUX0)$'; fi
          args+=(--connect-in "''${cin:-$def_in}"
                 --connect-out "''${cout:-~Scarlett.*:playback_(FL|AUX0)$,~Scarlett.*:playback_(FR|AUX1)$}")
        fi
        # App-scoped PipeWire tuning (what pw-jack -p does): PipeWire's libjack
        # and a quantum request for this client only.
        export LD_LIBRARY_PATH="${pwJack}''${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
        export PIPEWIRE_QUANTUM="$block/$rate"
        export PIPEWIRE_LATENCY="$block/$rate"
      fi

      openamp-engine "''${args[@]}" &
      engine=$!
      trap 'kill $engine 2>/dev/null || true; wait $engine 2>/dev/null || true' EXIT INT TERM
      for _ in $(seq 100); do [ -S "$sock" ] && break; kill -0 $engine 2>/dev/null || exit 1; sleep 0.1; done
      echo "openamp: UI on http://localhost:$port"
      openamp-control --engine-socket "$sock" --port "$port" \
        --graphs-dir ${openamp-engine}/share/openamp/graphs "$@"
    '';
  };
  # 60-minute (or any length) no-xrun / headroom test against a running engine.
  soak = writeShellApplication {
    name = "openamp-soak";
    runtimeInputs = [ openamp-engine ];
    text = ''
      exec ${python3.interpreter} -I ${../tests/soak.py} --ctl ${openamp-engine}/bin/openamp-ctl "$@"
    '';
  };
in
symlinkJoin {
  name = "openamp-0.1.0";
  paths = [
    launcher
    soak
    openamp-engine
    openamp-web
  ];
  passthru = {
    engine = openamp-engine;
    web = openamp-web;
  };
  meta = {
    description = "OpenAmp: NAM/IR guitar rig host with a touch UI";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
    mainProgram = "openamp";
  };
}
