{ self }:
{
  config,
  lib,
  pkgs,
  ...
}:

# services.openamp: the engine and control service as systemd *user* services
# for one desktop user, so they join that user's PipeWire session (the same
# graph as the desktop's audio, routed with JACK semantics via pw-jack).
#
# Nothing here changes system-wide audio defaults, CPU governors, kernel
# parameters or security settings unless an option below asks for it; every
# such option is off by default and documented in README.md.
let
  cfg = config.services.openamp;
  inherit (lib)
    mkEnableOption
    mkOption
    mkIf
    mkMerge
    types
    optional
    optionals
    optionalAttrs
    concatStringsSep
    escapeShellArgs
    literalExpression
    ;

  basePackage = self.packages.${pkgs.stdenv.hostPlatform.system}.openamp;
  enginePackage =
    if cfg.engine.march == null then
      basePackage.engine
    else
      basePackage.engine.overrideAttrs (old: {
        cmakeFlags = (old.cmakeFlags or [ ]) ++ [ "-DOPENAMP_MARCH=${cfg.engine.march}" ];
      });
  webPackage = basePackage.web;

  scarlettIn =
    if cfg.scarlett.guitarInput == 2 then "~Scarlett.*:capture_(FR|AUX1)$" else "~Scarlett.*:capture_(FL|AUX0)$";
  defaultIn = optional cfg.scarlett.enable scarlettIn;
  defaultOut = optionals cfg.scarlett.enable [
    "~Scarlett.*:playback_(FL|AUX0)$"
    "~Scarlett.*:playback_(FR|AUX1)$"
  ];

  rate = toString cfg.engine.sampleRate;
  block = toString cfg.engine.blockSize;
  engineArgs = [
    "--backend"
    cfg.engine.backend
    "--block"
    block
  ]
  ++ optionals (cfg.engine.backend == "jack") (
    [
      "--jack-name"
      cfg.engine.jackClientName
    ]
    ++ optionals (cfg.engine.connectInputs != [ ]) [
      "--connect-in"
      (concatStringsSep "," cfg.engine.connectInputs)
    ]
    ++ optionals (cfg.engine.connectOutputs != [ ]) [
      "--connect-out"
      (concatStringsSep "," cfg.engine.connectOutputs)
    ]
    ++ optionals (cfg.engine.connectMidi != [ ]) [
      "--connect-midi"
      (concatStringsSep "," cfg.engine.connectMidi)
    ]
  )
  ++ optionals (cfg.engine.backend == "virtual") [
    "--virtual-source"
    "guitar"
    "--rate"
    rate
    "--buffer"
    block
  ]
  ++ cfg.engine.extraArgs;

  controlArgs = [
    "--listen"
    cfg.control.listen
    "--port"
    (toString cfg.control.port)
    "--graphs-dir"
    "${enginePackage}/share/openamp/graphs"
  ]
  ++ lib.concatMap (h: [
    "--allow-host"
    h
  ]) cfg.control.allowHosts
  ++ optionals (cfg.control.tokenFile != null) [
    "--token-file"
    (toString cfg.control.tokenFile)
  ]
  ++ optionals (cfg.tone3000.clientIdFile != null) [
    "--tone3000-client-id-file"
    (toString cfg.tone3000.clientIdFile)
  ]
  ++ lib.concatMap (d: [
    "--sfz-dir"
    d
  ]) cfg.control.sfzDirs
  ++ optionals (cfg.control.publicUrl != null) [
    "--public-url"
    cfg.control.publicUrl
  ]
  ++ cfg.control.extraArgs;

  uiUrl = "http://localhost:${toString cfg.control.port}/";
  launcher = pkgs.writeShellScriptBin "openamp-ui" ''
    url=${uiUrl}
    systemctl --user start openamp-control.service >/dev/null 2>&1 || true
    for _ in $(seq 50); do  # up to 5 s for the UI to answer after a cold start
      ${pkgs.curl}/bin/curl -fs -o /dev/null "$url" && break
      sleep 0.1
    done
    for b in chromium chromium-browser google-chrome-stable google-chrome brave vivaldi; do
      if command -v "$b" >/dev/null 2>&1; then exec "$b" --app="$url" --class=OpenAmp; fi
    done
    exec ${pkgs.xdg-utils}/bin/xdg-open "$url"
  '';
  desktopItem = pkgs.makeDesktopItem {
    name = "openamp";
    desktopName = "OpenAmp";
    genericName = "Guitar amp and effects";
    comment = "Live guitar rig: NAM amps, cab IRs, effects, tuner";
    exec = "${launcher}/bin/openamp-ui";
    icon = "openamp";
    categories = [ "AudioVideo" "Audio" "Music" ];
    keywords = [ "guitar" "amp" "nam" "tuner" "pedal" ];
    startupWMClass = "OpenAmp";
  };
  iconPackage = pkgs.runCommand "openamp-icon" { } ''
    install -Dm644 ${../assets/icon.svg} $out/share/icons/hicolor/scalable/apps/openamp.svg
  '';

  # Wrapper scripts (not raw ExecStart lines): systemd would expand the `$`
  # in port regexes. Paths come from the directories systemd creates.
  # The JACK engine remembers the last-used routing in the state directory.
  engineScript = pkgs.writeShellScript "openamp-engine-start" ''
    exec ${enginePackage}/bin/openamp-engine --socket "$RUNTIME_DIRECTORY/engine.sock" ${
      lib.optionalString (cfg.engine.backend == "jack") ''--routing-file "$STATE_DIRECTORY/routing.json" ''
    }${escapeShellArgs engineArgs}
  '';
  controlScript = pkgs.writeShellScript "openamp-control-start" ''
    exec ${webPackage}/bin/openamp-control --engine-socket "$XDG_RUNTIME_DIR/openamp/engine.sock" \
      --state-dir "$STATE_DIRECTORY" ${escapeShellArgs controlArgs}
  '';
  isLoopback = a: a == "127.0.0.1" || a == "::1" || a == "localhost" || lib.hasPrefix "127." a;
in
{
  options.services.openamp = {
    enable = mkEnableOption "OpenAmp, a live guitar rig host (NAM amp models, cab IRs, stereo FX) with a touch UI";

    user = mkOption {
      type = types.str;
      example = "alice";
      description = ''
        The desktop user whose session runs OpenAmp. The engine joins that
        user's PipeWire session, so it must be the user logged in at the
        laptop. The services are user services bound to this user only.
      '';
    };

    autoStart = mkOption {
      type = types.bool;
      default = true;
      description = "Start OpenAmp when the user's session starts (otherwise: `systemctl --user start openamp-control`).";
    };

    desktopEntry = mkOption {
      type = types.bool;
      default = true;
      description = ''
        Add an "OpenAmp" app-launcher entry (fuzzel, rofi, GNOME, KDE...). It
        starts the services if needed and opens the UI in its own window
        (Chromium-family browsers, `--app`) or else in the default browser.
      '';
    };

    engine = {
      backend = mkOption {
        type = types.enum [
          "jack"
          "virtual"
        ];
        default = "jack";
        description = ''
          `jack` runs through PipeWire's JACK implementation (or a real jackd).
          `virtual` needs no audio hardware: a synthetic guitar input and a
          wall-clock timer (for demos, CI and VM tests).
        '';
      };
      sampleRate = mkOption {
        type = types.ints.positive;
        default = 48000;
        example = 44100;
        description = ''
          Sample rate the engine asks PipeWire to run the graph at. 48 kHz is
          the default (the rate NAM captures are trained at). Set it to the
          interface's own rate when that is fixed, e.g. 44100 for a Mooer
          GE150 Pro Li: the graph then runs at that rate (no resampling of the
          USB stream, which otherwise causes xruns at small buffers) and each
          NAM model runs at its training rate behind a Lanczos resampler
          (~0.6 ms). Any rate other than 48000 is added to PipeWire's
          `default.clock.allowed-rates` (a global PipeWire setting: other apps'
          audio is resampled while OpenAmp holds the graph at this rate). The
          Scarlett rule below also pins the Scarlett to this rate.
        '';
      };
      blockSize = mkOption {
        type = types.enum [
          32
          64
          128
          256
        ];
        default = 64;
        description = ''
          Engine block size in frames, and the PipeWire quantum requested for
          the engine only (PIPEWIRE_QUANTUM / node.latency, as `pw-jack -p`
          does). Other apps are unaffected unless they are in the same graph
          at the same time, in which case PipeWire runs the smallest request.
          64 @ 48 kHz = 1.33 ms per period. 32 halves that at roughly twice the
          CPU overhead and xrun risk; 128 is the safe fallback.
          Keys mode asks for 256 instead (changeable per mode in the I/O tab).
        '';
      };
      jackClientName = mkOption {
        type = types.str;
        default = "openamp";
        description = "JACK client name (port names become `<name>:in_1` etc.).";
      };
      connectInputs = mkOption {
        type = types.listOf types.str;
        default = defaultIn;
        defaultText = literalExpression ''[ "~Scarlett.*:capture_(FL|AUX0)$" ] # when scarlett.enable'';
        description = ''
          Default source port for each engine input (in_1, in_2, ...), used
          until that input is routed some other way. The engine remembers the
          last-used connections (made in the UI's I/O tab, qpwgraph, pw-link...)
          in `~/.local/state/openamp/routing.json` and follows those from then
          on, across restarts and re-plugging; delete the file to go back to
          these defaults. A spec starting with `~` is a POSIX regular
          expression matched against JACK port names (so the device's USB
          serial does not matter); several specs for one input are joined with
          `|` (not inside a regex). Autoconnect re-runs when ports appear, so
          plugging the interface in later works. Discover names with
          `pw-jack jack_lsp -p` (see README).
        '';
      };
      connectOutputs = mkOption {
        type = types.listOf types.str;
        default = defaultOut;
        defaultText = literalExpression ''[ "~Scarlett.*:playback_(FL|AUX0)$" "~Scarlett.*:playback_(FR|AUX1)$" ]'';
        description = ''
          Default destination port(s) for each engine output (out_1, out_2,
          ...). Same syntax as connectInputs, and likewise only used until the
          output has been routed (the last-used routing is remembered).
        '';
      };
      connectMidi = mkOption {
        type = types.listOf types.str;
        default = [ "@hardware" ];
        example = [ "~.*FCB1010.*" ];
        description = ''
          MIDI sources (keyboards for keys mode, foot controllers) for the
          engine's midi_in port. Unlike audio, MIDI sources add up: the engine
          connects every port these match (`~regex`), plus the ones you
          connected yourself last time. `@hardware` is every physical MIDI
          source (USB keyboards and controllers, as they are plugged in) except
          ALSA's "Midi Through". `[ ]`: only what you connect yourself.
        '';
      };
      march = mkOption {
        type = types.nullOr types.str;
        default = null;
        example = "x86-64-v3";
        description = ''
          Build the engine with `-march=<value>` (rebuilds it locally). The
          Ryzen 7940HS supports `x86-64-v4`; `x86-64-v3` (AVX2/FMA) is a safe
          choice, and it (or higher) turns on NAM's A2 planar kernels: A2 amps
          run about 3x faster. null builds the portable binary.
        '';
      };
      extraArgs = mkOption {
        type = types.listOf types.str;
        default = [ ];
        description = "Extra `openamp-engine` arguments.";
      };
      lv2Plugins = mkOption {
        type = types.listOf types.package;
        default = with pkgs; [
          mda_lv2
          setbfree
          sfizz-ui
        ];
        defaultText = literalExpression "with pkgs; [ mda_lv2 setbfree sfizz-ui ]";
        example = literalExpression "with pkgs; [ mda_lv2 setbfree x42-plugins ]";
        description = ''
          LV2 plugin packages the engine can host (the "+ Add" list): the
          instruments of the keys rig (mda Piano, EPiano and JX10 synth; the
          setBfree tonewheel organ; the sfizz SFZ sampler, for sampled
          instruments such as the Salamander grand piano) by default. Plugins in ~/.lv2 and in the
          system and user profiles are found as well.
        '';
      };
    };

    control = {
      listen = mkOption {
        type = types.str;
        default = "127.0.0.1";
        description = ''
          Address the UI/control service binds. The default is loopback only:
          nothing on the network can reach the amp. A non-loopback address
          requires `remoteAccess = true` and a `tokenFile`.
        '';
      };
      port = mkOption {
        type = types.port;
        default = 8484;
        description = "HTTP port of the UI and API.";
      };
      remoteAccess = mkOption {
        type = types.bool;
        default = false;
        description = ''
          Explicit opt-in for using the UI from another device (phone/tablet).
          Remote clients must present the token from `tokenFile` (open
          `http://<host>:<port>/login?token=...` once; it sets an HttpOnly,
          SameSite=Lax cookie). Traffic is plain HTTP, so only enable this
          on a network you trust, or put a TLS reverse proxy in front.
        '';
      };
      tokenFile = mkOption {
        type = types.nullOr types.path;
        default = null;
        example = "/run/secrets/openamp-token";
        description = ''
          File containing the remote-access token (>= 16 characters), readable
          by the user. Keep it out of the Nix store: use an absolute path
          string managed by sops-nix/agenix or created by hand
          (`openssl rand -hex 24 > ~/.config/openamp/token; chmod 600 ...`).
        '';
      };
      allowHosts = mkOption {
        type = types.listOf types.str;
        default = [ ];
        example = [ "z16.local" ];
        description = "Extra Host header values accepted (the names remote clients use to reach this machine).";
      };
      openFirewall = mkOption {
        type = types.bool;
        default = false;
        description = "Open `port` in the firewall (only meaningful with remoteAccess).";
      };
      publicUrl = mkOption {
        type = types.nullOr types.str;
        default = null;
        description = "Base URL the browser uses (for the TONE3000 OAuth redirect). Default http://localhost:<port>.";
      };
      sfzDirs = mkOption {
        type = types.listOf types.str;
        default = [ "~/Music/sfz" ];
        example = [
          "~/Music/sfz"
          "/srv/samples"
        ];
        description = ''
          Folders searched (4 levels deep) for SFZ instruments, such as the
          Salamander Grand Piano, offered by "Choose SFZ…" on an sfizz block.
          `~` is the user's home. Sample libraries are large downloads you
          put here yourself; nothing is fetched or stored in the Nix store.
        '';
      };
      extraArgs = mkOption {
        type = types.listOf types.str;
        default = [ ];
        description = "Extra `openamp-control` arguments.";
      };
    };

    tone3000.clientIdFile = mkOption {
      type = types.nullOr types.path;
      default = null;
      description = ''
        File holding your TONE3000 OAuth client id, enabling "Browse & select a
        tone" in the Library tab. Register the redirect URI
        `http://localhost:<port>/tone3000/callback` with TONE3000. The id is
        not a secret in the OAuth sense (PKCE public client) but is still kept
        out of this repository; tokens are stored per user with mode 0600.
      '';
    };

    scarlett = {
      enable = mkOption {
        type = types.bool;
        default = true;
        description = ''
          Default routing and a scoped WirePlumber rule for a Focusrite Scarlett
          2i2 (3rd gen): guitar input -> engine, engine out_1/out_2 -> line outs
          1/2. The 2i2's headphone output mirrors line outs 1/2 in hardware, so
          headphones hear the same stereo mix (they are not a separate bus).
        '';
      };
      guitarInput = mkOption {
        type = types.enum [
          1
          2
        ];
        default = 1;
        description = "Which Scarlett input jack the guitar is plugged into (set it to INST).";
      };
      tuneDevice = mkOption {
        type = types.bool;
        default = true;
        description = ''
          WirePlumber rule scoped to Scarlett ALSA nodes only: fixed 48 kHz, no
          suspend-on-idle (avoids a pop and a re-sync when audio starts), small
          ALSA headroom. Other devices keep their settings.
        '';
      };
      proAudioProfile = mkOption {
        type = types.bool;
        default = false;
        description = ''
          Switch the Scarlett to PipeWire's "Pro Audio" profile (ports AUX0/AUX1
          instead of FL/FR, no channel mixing). Both namings are matched by the
          default routing.
        '';
      };
      directMonitorOff = mkOption {
        type = types.bool;
        default = false;
        description = ''
          At session start, try to switch the 2i2's hardware Direct Monitor off
          via the scarlett2 ALSA mixer (`amixer -c USB cset name='Direct
          Monitor Playback Switch' off`), so you hear only the processed signal.
          Control names differ by kernel/firmware: verify with `amixer -c USB
          scontrols` first, or just press the front-panel button so its LED is
          off. Off by default because it touches hardware state.
        '';
      };
    };

    realtime = {
      enable = mkOption {
        type = types.bool;
        default = true;
        description = ''
          Let the audio thread run with real-time priority: enables rtkit (the
          standard desktop way PipeWire grants RT) and PAM limits for the
          `audio` group (rtprio 95, unlimited memlock so the engine can mlock
          its buffers). Adds `user` to `audio` when addUserToAudioGroup is set.
        '';
      };
      addUserToAudioGroup = mkOption {
        type = types.bool;
        default = true;
        description = "Add `user` to the `audio` group (needed for the PAM limits above).";
      };
      specialisation = mkOption {
        type = types.bool;
        default = false;
        description = ''
          Add an opt-in boot entry `openamp-live` for gigs: `threadirqs` (IRQ
          handlers become schedulable threads so audio can outrank them) and the
          `performance` CPU governor. It does not disable CPU mitigations or any
          security feature; normal boots are unchanged. Only worth it if the
          60-minute xrun test (README) fails on the normal boot entry.
        '';
      };
    };
  };

  config = mkIf cfg.enable (mkMerge [
    {
      assertions = [
        {
          assertion = isLoopback cfg.control.listen || cfg.control.remoteAccess;
          message = "services.openamp.control.listen = ${cfg.control.listen} needs control.remoteAccess = true (and a tokenFile).";
        }
        {
          assertion = !cfg.control.remoteAccess || cfg.control.tokenFile != null;
          message = "services.openamp.control.remoteAccess requires control.tokenFile.";
        }
        {
          assertion = !cfg.control.openFirewall || cfg.control.remoteAccess;
          message = "services.openamp.control.openFirewall only makes sense with control.remoteAccess.";
        }
        {
          assertion = cfg.engine.backend != "jack" || config.services.pipewire.enable;
          message = "services.openamp with the jack backend expects services.pipewire.enable = true (or set engine.backend = \"virtual\").";
        }
      ];

      warnings =
        optional (cfg.control.tokenFile != null && lib.hasPrefix builtins.storeDir (toString cfg.control.tokenFile))
          "services.openamp.control.tokenFile is in the Nix store, which is world-readable. Use an absolute path string outside the store (e.g. managed by sops-nix/agenix).";

      environment.systemPackages = [ basePackage ] ++ optionals cfg.desktopEntry [ launcher desktopItem iconPackage ];

      systemd.user.services.openamp-engine = {
        description = "OpenAmp real-time audio engine";
        unitConfig.ConditionUser = cfg.user;
        after = [
          "pipewire.service"
          "wireplumber.service"
        ];
        wants = optional (cfg.engine.backend == "jack") "pipewire.service";
        environment = {
          LV2_PATH = concatStringsSep ":" (
            map (p: "${p}/lib/lv2") cfg.engine.lv2Plugins
            ++ [
              "%h/.lv2"
              "/etc/profiles/per-user/${cfg.user}/lib/lv2"
              "/run/current-system/sw/lib/lv2"
            ]
          );
        }
        // optionalAttrs (cfg.engine.backend == "jack") {
          # What `pw-jack -p <block>` sets up, scoped to this service only.
          LD_LIBRARY_PATH = "${config.services.pipewire.package.jack}/lib";
          PIPEWIRE_QUANTUM = "${block}/${rate}";
          PIPEWIRE_LATENCY = "${block}/${rate}";
          PIPEWIRE_PROPS = "{ node.description = \"OpenAmp\" media.role = \"Production\" }";
        };
        serviceConfig = {
          ExecStart = engineScript;
          RuntimeDirectory = "openamp";
          RuntimeDirectoryMode = "0700";
          StateDirectory = "openamp"; # routing.json (shared with the control service)
          StateDirectoryMode = "0700";
          Restart = "on-failure";
          RestartSec = 2;
          # Exit code 3 = the audio server went away; restart when it returns.
          # No LimitRTPRIO/LimitMEMLOCK here: a user unit cannot exceed the user
          # manager's hard limits (it would fail with 205/LIMITS until the next
          # login). RT comes from rtkit via PipeWire's libjack; the PAM limits
          # below apply from the next login, and mlockall is best-effort.
          NoNewPrivileges = true;
          LockPersonality = true;
          RestrictNamespaces = true;
        };
        wantedBy = optional cfg.autoStart "default.target";
      };

      systemd.user.services.openamp-control = {
        description = "OpenAmp control service and touch UI";
        unitConfig.ConditionUser = cfg.user;
        after = [ "openamp-engine.service" ];
        wants = [ "openamp-engine.service" ];
        serviceConfig = {
          ExecStart = controlScript;
          StateDirectory = "openamp";
          StateDirectoryMode = "0700";
          Restart = "on-failure";
          RestartSec = 2;
          NoNewPrivileges = true;
          LockPersonality = true;
          RestrictNamespaces = true;
          RestrictRealtime = true; # the control service never needs RT
          RestrictAddressFamilies = [
            "AF_UNIX"
            "AF_INET"
            "AF_INET6"
          ];
        };
        wantedBy = optional cfg.autoStart "default.target";
      };

      networking.firewall.allowedTCPPorts = mkIf (cfg.control.remoteAccess && cfg.control.openFirewall) [
        cfg.control.port
      ];
    }

    (mkIf cfg.realtime.enable {
      security.rtkit.enable = true;
      security.pam.loginLimits = [
        {
          domain = "@audio";
          item = "rtprio";
          type = "-";
          value = "95";
        }
        {
          domain = "@audio";
          item = "memlock";
          type = "-";
          value = "unlimited";
        }
      ];
      users.users.${cfg.user}.extraGroups = mkIf cfg.realtime.addUserToAudioGroup [ "audio" ];
    })

    (mkIf (cfg.engine.backend == "jack" && cfg.engine.sampleRate != 48000) {
      # Let the graph switch to the engine's rate (default allows 48 kHz only).
      services.pipewire.extraConfig.pipewire."51-openamp-rate"."context.properties"."default.clock.allowed-rates" =
        lib.unique [
          cfg.engine.sampleRate
          48000
        ];
    })

    (mkIf (cfg.engine.backend == "jack" && cfg.scarlett.enable && cfg.scarlett.tuneDevice) {
      # Scoped to the Scarlett's ALSA nodes; nothing global changes.
      services.pipewire.wireplumber.extraConfig."51-openamp-scarlett" = {
        "monitor.alsa.rules" = [
          {
            matches = [ { "node.name" = "~alsa_(input|output).usb-Focusrite_Scarlett_2i2.*"; } ];
            actions.update-props = {
              "audio.rate" = cfg.engine.sampleRate;
              "api.alsa.headroom" = 0;
              "session.suspend-timeout-seconds" = 0;
              "node.pause-on-idle" = false;
            };
          }
        ]
        ++ optional cfg.scarlett.proAudioProfile {
          matches = [ { "device.name" = "~alsa_card.usb-Focusrite_Scarlett_2i2.*"; } ];
          actions.update-props."device.profile" = "pro-audio";
        };
      };
    })

    (mkIf cfg.scarlett.directMonitorOff {
      systemd.user.services.openamp-direct-monitor-off = {
        description = "Switch Scarlett 2i2 hardware Direct Monitor off (best effort)";
        unitConfig.ConditionUser = cfg.user;
        before = [ "openamp-engine.service" ];
        serviceConfig = {
          Type = "oneshot";
          ExecStart = "-${pkgs.alsa-utils}/bin/amixer -c USB -q cset name='Direct Monitor Playback Switch' off";
        };
        wantedBy = optional cfg.autoStart "default.target";
      };
    })

    (mkIf cfg.realtime.specialisation {
      specialisation.openamp-live.configuration = {
        system.nixos.tags = [ "openamp-live" ];
        boot.kernelParams = [ "threadirqs" ];
        powerManagement.cpuFreqGovernor = lib.mkForce "performance";
      };
    })
  ]);
}
