<img src="assets/icon.svg" width="64" height="64" alt="">

# OpenAmp

OpenAmp is a live guitar rig host for NixOS. It runs a native C++ real-time
engine for [Neural Amp Modeler](https://github.com/sdatkinson/NeuralAmpModelerCore)
models (A1 WaveNet/LSTM and A2 slimmable models), cabinet IRs, a noise gate, a FET compressor, a polyphonic octave, gain, EQ and pan, two
drives, stereo chorus and delay, a hall reverb, an ambient reverb (a port of the
[Cloud Seed](https://github.com/GhostNoteAudio/CloudSeedCore) algorithm) and LV2 plugins. A localhost touch UI and control service, written
in Effect-TS (`effect` 4.2 and `effect/ui`), drives the engine.

A **Guitar / Keys** toggle in the top bar switches it into a keys rig: a MIDI
keyboard plays instrument blocks (a built-in pad synth, and LV2 pianos,
electric piano, synths and a tonewheel organ) through the same effects. See
[Keys mode](#keys-mode-sunday-pw-keys).

The primary target is a ThinkPad Z16 Gen 2 (Ryzen 9 PRO 7940HS, touch screen)
with a Focusrite Scarlett 2i2 (3rd gen). Guitar goes into input 1, and the
processed stereo rig comes out of line outs 1/2. The 2i2's headphone jack
mirrors those outputs, and hardware Direct Monitor should be off.

- [Quick start](#quick-start)
- [Install on the laptop (NixOS module)](#install-on-the-laptop-nixos-module)
- [Using it](#using-it)
- [Worship pedalboard](#worship-pedalboard)
- [Keys mode (Sunday P&W Keys)](#keys-mode-sunday-pw-keys)
- [Scarlett 2i2 routing, ports and Direct Monitor](#scarlett-2i2-routing-ports-and-direct-monitor)
- [Latency and PipeWire tuning](#latency-and-pipewire-tuning)
- [Module options](#module-options)
- [Architecture](#architecture)
- [Tests and results](#tests-and-results)
- [Tests that need the hardware](#tests-that-need-the-hardware)
- [Pi 5 / GPIO / display boundaries](#pi-5--gpio--display-boundaries)
- [Independent review](#independent-review)
- [Limitations](#limitations)

## Quick start

Everything is a Nix flake. Without flakes enabled globally, prefix commands
with `nix --extra-experimental-features 'nix-command flakes'`.

```sh
# No audio hardware: synthetic guitar into the engine, UI on http://localhost:8484
nix run .#openamp -- --virtual

# Scarlett 2i2 through PipeWire's JACK: guitar in input 1 -> line outs 1/2
nix run .#openamp
nix run .#openamp -- --input 2 --block 32      # guitar in input 2, 32-frame periods
nix run .#openamp -- --help
```

To get a fullscreen touch UI, press F11 in the browser, or run
`chromium --app=http://localhost:8484 --start-fullscreen`, or the ⛶ button in
the top bar.

Other entry points:

| command | what |
|---|---|
| `nix run .#engine -- --help` | the engine on its own (JACK or virtual backend, Unix control socket) |
| `nix run .#control -- --help` | the control service and UI on its own |
| `nix run .#ctl -- status` | talk to a running engine (`telemetry`, `get_graph`, `set_param`, `ports`, `watch`, …) |
| `nix run .#render -- --graph G.json --input di.wav --output out.wav` | offline WAV render through any graph |
| `nix run .#bench -- --graph G.json --blocks 32,64,128` | DSP cost per block size |
| `nix run .#soak -- --minutes 60` | the 60-minute no-xrun/headroom test against the running engine |
| `nix develop` | dev shell: cmake/ninja, Node 24, jackd (dummy driver), `jack_iodelay`, `pw-*`, lilv, … |

## Install on the laptop (NixOS module)

Nothing in this repository changes your machine until you import the module
and rebuild. Nothing has been applied, switched or pushed anywhere. The repo is
local only and its changes are **staged but not committed**, because no git
identity is configured. Commit first with your own identity: a `git+file:` flake
input only sees committed files.

1. Add the flake as an input of the laptop's system flake:

   ```nix
   # flake.nix of your NixOS configuration
   inputs.openamp.url = "git+file:///path/to/openamp";   # or a git remote once you push it
   # optional; tested with nixos-26.11 (ddb397f):
   # inputs.openamp.inputs.nixpkgs.follows = "nixpkgs";

   outputs = { nixpkgs, openamp, ... }: {
     nixosConfigurations.z16 = nixpkgs.lib.nixosSystem {
       system = "x86_64-linux";
       modules = [ ./configuration.nix openamp.nixosModules.default ];
     };
   };
   ```

2. Enable it in the configuration (the user must be the one logged in at the laptop):

   ```nix
   services.pipewire.enable = true;          # already true on most desktops
   services.openamp = {
     enable = true;
     user = "<your login>";
     # Everything below is the default; listed for orientation.
     engine.blockSize = 64;                  # 32 | 64 | 128
     scarlett.guitarInput = 1;
     scarlett.directMonitorOff = false;      # true = try to switch it off via ALSA mixer at login
     realtime.enable = true;                 # rtkit + @audio rtprio/memlock limits
     realtime.specialisation = false;        # optional "openamp-live" boot entry (see below)
     # engine.connectMidi = [ "@hardware" ];      # every USB MIDI keyboard/controller (default)
     # engine.lv2Plugins = with pkgs; [ mda_lv2 setbfree sfizz-ui ];  # keys-mode instruments (default)
     # control.sfzDirs = [ "~/Music/sfz" ];          # where SFZ instruments are found (default)
     # engine.march = "x86-64-v3";                # AVX2/FMA: ~3x faster A2 amps (see "NAM speed")
   };
   ```

3. Build first, then activate. Run these yourself; this project never runs them:

   ```sh
   nixos-rebuild build --flake .#z16             # evaluate + build only
   sudo nixos-rebuild test --flake .#z16         # activate until next reboot
   sudo nixos-rebuild switch --flake .#z16       # make it the boot default
   # first time only: log out and in (new `audio` group membership), then
   systemctl --user status openamp-engine openamp-control
   xdg-open http://localhost:8484                 # or "OpenAmp" in your app launcher
   ```

The engine and the control service are systemd **user** services
(`openamp-engine`, `openamp-control`), so they join your PipeWire session.
Logs: `journalctl --user -u openamp-engine -u openamp-control -f`.
State (presets, imported models/IRs, MIDI map, session) lives in
`~/.local/state/openamp` (mode 0700). The engine socket is
`$XDG_RUNTIME_DIR/openamp/engine.sock` (directory 0700, socket 0600).

## Using it

- **Rig tab:** the signal chain drawn as a pedalboard that fits one screen.
  - Each block is a pedal in its category colour, with an LED, its two most
    useful values, a level meter and a round **footswitch** (bypass,
    crossfaded). The amp shows the capture, its model type, *amp + cab* /
    *amp only*, and the calibration it gets. A switched-off or empty Cabinet IR
    is drawn as a dashed slot ("In the amp capture"). The wire turns double
    where the signal becomes stereo. **IN** and **OUT** have their own meters.
  - Tap a pedal to edit it. Continuous controls are **knobs**: drag up or down
    (Shift for fine), or use the arrow keys. Tap a knob without turning it for
    fine steps, **Reset** and **MIDI learn**. Toggles and choices stay buttons.
  - Knobs with an amber arc and dot are *set per scene*: they differ between
    the preset's scenes. The side panel has a table of those values for every
    scene, plus a picture of what the block does (the reverb tail and its RT60,
    the delay's repeats with a big TAP, the capture's details).
  - Edit the chain with **+ Add after** (any block from the catalog), **Move**
    and **Remove**.
- **Choosing a capture or IR:** in an amp or cab editor, **Choose capture… /
  Choose IR…** opens a picker.
  - It has search ("ac30", "pedal", "edge"…), filters (*Amp + cab*, *Amp
    only*, *Pedals*, *★ Favourites*), and captures grouped by amp and by who
    made them. Each row shows the tone tag, what the capture includes and its
    calibration.
  - The detail pane explains the capture: the level it was captured at against
    your interface, the calibration, loudness and model type.
  - **Amp-only captures** list all your IRs, best match first (shared words such as
    "AC30"). **Load amp + cab IR** loads both and switches the Cabinet IR on in
    one step; **No IR** switches a running Cabinet IR off. **Amp + cab captures**
    say they will switch a running Cabinet IR off, and do so when loaded. These
    cab switches apply to every scene of the preset, not just the current one.
- **Stage tab:** a screen for playing, not editing. Four big scene buttons
  list what is on in each scene; big footswitches cover the drive, modulation
  and time blocks; a big **TAP** shows the tempo and echo time; the output
  meter and the tuner sit alongside. Nothing on it opens an editor. Keys (or a
  USB foot controller that sends keys): **A–D** scenes, **1–6** footswitches,
  **T** tap, **U** tuner, **M** mute. **✎ Edit** goes back to the Rig tab.
- **Tuner:** **♮ Tune** in the top bar (or the card on the Stage tab, or **U**).
  The engine listens to the input the rig uses and mutes the output while the
  tuner is open, without touching your own mute. It shows the note, a cents
  needle (green within ±3 cents) and the frequency. It reads 45 Hz–1.4 kHz
  (low B to the 12th fret of the high E and above), to within half a cent on a
  steady harmonic test note; a real string's slightly sharp upper partials can
  add a few cents. A reading appears only once two analyses in a row agree
  (about 0.1 s apart), so a pick attack or an octave slip never flashes up. Above
  48 kHz it analyses a decimated copy, so the cost stays the same.
- **Presets and scenes:**
  - **‹ ›** beside the preset name step through the saved presets. Tap the name to load, create (from templates) or delete presets.
  - The coloured buttons are scenes, which store parameter and bypass snapshots within a preset. Switching scenes never rebuilds the graph, so it is instant and click-free.
  - **Save** writes the preset (atomic write). The dot next to the name means unsaved changes.
- **Library tab:**
  - Import `.nam` models and `.wav` IRs, either by upload or from a path on the laptop.
  - Assign them to blocks and delete them.
  - **TONE3000:** "Browse & select a tone" opens TONE3000's own picker (OAuth PKCE). The chosen tone's models are downloaded with title/creator/license attribution. This needs your own client id (`services.openamp.tone3000.clientIdFile`); the repo contains no credentials.
- **FET compressor block** (`comp`, in *+ Add after* under dynamics): a
  1176-style studio compressor, the circuit the Cali76 pedal is built on. Put
  it first, right after IN.
  - **Input** drives a fixed threshold (about a picked note's body on a DI), so
    turning it up compresses harder; **Output** sets the level. At the defaults
    (Input +6 dB, 4:1, 2 ms, 250 ms) it evens out a guitar at about the same
    average level, so switching it on doesn't jump.
  - **Attack** 20 µs to 20 ms: around 2 ms lets the pick through, the fastest
    clamps it. **Release** 50 ms to 1.1 s, and it lengthens after long
    compression, as the real unit does.
  - **Ratio** 4:1, 8:1, 12:1, 20:1 or **all** (all-buttons mode: past
    limiting, so harder playing comes out slightly quieter and dirtier; raise
    Output to make up the level).
  - **Mix** blends the dry signal back in (parallel compression). A little
    FET colour (2nd harmonic) grows with gain reduction. No added latency.
  - The tile shows the ratio and a gain-reduction meter (amber bar and dB).
- **Poly octave block** (`octave`, in *+ Add after* under pitch): a POG2-style
  polyphonic octave generator. Put it before the amps.
  - Five level sliders: **−2 oct**, **−1 oct**, **Dry**, **+1 oct**, **+2 oct**.
    Organ: Dry with −1 and +1; 12-string: Dry with a little +1 and Detune.
  - **Attack** swells the octaves in after each note (1 ms = instant, up to
    2 s for pads). **Filter** and **Q** are a resonant low-pass on the
    octaves; **Detune** adds a slowly moving, slightly detuned copy;
    **Level** sets the output.
  - Chords work: the input is split into about a band per semitone, and every
    partial of every note gets its own octave. Bends and vibrato move between
    bands smoothly. The dry signal has no added latency.
  - Note starts: telling close notes apart takes time (about 1 / their
    frequency gap), so a second, fast filter bank with wide bands plays each
    new note's octaves until the accurate one catches up, then hands back.
    Time to full level (Dry off): −1 / +1 octave 3.5–10 ms (10–23 ms without
    the fast bank), +2 octave 5–12 ms (20–35 ms). A held chord never brings
    the fast bank in. The +2 octave can dip 3–5 dB as it hands back (about
    10 dB on low E).
  - Cost: about 55 µs per 64-sample block on a Ryzen 9 8945HS (4 % of the
    budget), down from 142 µs. The per-band loops are vectorised: AVX2 where
    the CPU has it (picked at load time, so the portable build gets it too),
    otherwise SSE2 (77 µs), and NEON on ARM. The output is the same as before,
    bit for bit, and the same on x86 and ARM.
- **Tape echo block** (`tape`, in *+ Add after* under time): a Space Echo /
  Echoplex-style tape delay. Mono tape, stereo dry; the echoes come out on both
  sides.
  - **Time** 40 ms to 2 s, or **Sync** to the tapped tempo (same note values
    and TAP as the stereo delay). Changing it behaves like the motor: the
    pitch glides while the tape speeds up or slows down.
  - **Heads:** the long head alone, or short + long, middle + long or all
    three (playback heads at 1/3, 2/3 and 1 of Time, as on a multi-head echo).
  - **Repeats** goes to 110 %: past 100 % it runs away into a howl that the
    tape's saturation holds at a steady level instead of letting it explode.
  - **Wow & flutter:** slow and fast tape-speed wobble (up to about 8 and 5
    cents); each repeat picks up more of it.
  - **Tape age:** narrows the playback band (high end 9 kHz → 2.8 kHz, low
    end 50 → 160 Hz), so every repeat is darker and thinner than the last.
  - **Saturation:** how hard the record head is hit: rounder, more compressed
    repeats, and a quieter runaway.
  - Under 1 % of one CPU core.
- **NAM amp block, phase invert:** **Phase invert** flips the block's output
  polarity (a red **Ø** on its tile shows it is on). Use it to line up two amp
  captures in a stereo rig when one model inverts and the other doesn't: if the
  two sides sound thin or hollow summed to mono, flip one. The flip ramps through
  zero over 20 ms, so it can be toggled while playing.
- **NAM amp block, level calibration:** many captures record the level they
  were made at (`input_level_dbu`: the analogue level that was 0 dBFS at the
  amp's input). With **Calibrate** on (the default), the block adds
  *Interface level − capture level* of gain in front of the model, so your
  guitar drives the model as hard as it would drive the real amp.
  - **Interface level** defaults to **12.5 dBu**, the Scarlett 2i2 (3rd gen)
    instrument input at *minimum gain* (Focusrite's spec). Calibration is only
    right with the 2i2's gain knob fully down; if you turn it up, lower
    Interface level by the same amount or use the Input slider by ear.
  - Signal Theory captures say 6.5 dBu, so they get +6 dB; Tone Factor's
    Princeton says 12.5 dBu, so it gets 0 dB. Captures without the field are
    left alone.
  - **Pedal captures** (`gear_type: pedal`) that also record `output_level_dbu`
    are put back to the interface's scale at their output, so a calibrated amp
    after them is hit at the real pedal's level. Their output is not
    loudness-normalised.
  - The block's info shows the capture level, the calibration applied and
    what the capture includes: *amp + cab* (turn the Cabinet IR off), *amp
    only* (load a cab IR after it) or *pedal* (put it before the amp).
- **I/O tab:** the engine's JACK ports and their connections, with buttons to connect and disconnect them. **Host buffer** per mode (Server, 64 to 1024: what OpenAmp asks PipeWire/JACK for; keys mode starts at 256). Block size 32/64/128 (the engine's internal block; rebuilds the plan live). **DSP per block:** each block's average and peak time per call and its overruns (periods that ran out of time with this block the slowest), with Reset.
- **MIDI tab:**
  - Map CC, PC or note messages to a parameter, bypass, scene, preset or mute.
  - "Learn" takes the next incoming message.
  - CC ≥ 64 means on for toggles; PC and note messages toggle.
- **Mute** (top bar) ramps the master output down and back up in 20 ms. The ring shows the DSP load (worst block of the last moment), then dropouts (xruns) and the rate/block.

Remote use from a phone or tablet is off by default and needs an explicit opt-in:

```nix
services.openamp.control = {
  listen = "0.0.0.0";
  remoteAccess = true;
  tokenFile = "/home/<you>/.config/openamp/token";  # NOT a Nix path literal (would land in the store)
  allowHosts = [ "z16.local" ];
  openFirewall = true;
};
```

```sh
install -d -m700 ~/.config/openamp && openssl rand -hex 24 > ~/.config/openamp/token && chmod 600 ~/.config/openamp/token
# on the phone, once:  http://z16.local:8484/login?token=<contents of the file>
```

The connection is plain HTTP. Only enable remote access on a network you trust,
or put a TLS reverse proxy in front of it.

## Worship pedalboard

The **Worship board** template sets up a typical worship rig in the
`Presets → New` sheet: two drives, a stereo chorus, a dotted-eighth stereo
delay with tap tempo and a big ambient stereo reverb, with four footswitch scenes.

![Worship board in the OpenAmp UI: the pedalboard with the ambient reverb open](docs/worship-board.png)

![Stage mode with the tuner open](docs/stage-mode.png)

```
guitar ─► gate ─► Drive 1 ─► Drive 2 ─► amp (NAM) ─► cab IR ─► EQ ─► chorus ─► delay ─► reverb ─► line out 1 (L)
                 transparent  mid boost  clean capture  stereo    90 Hz–9 kHz  stereo   dotted 1/8   stereo     line out 2 (R)
```

1. **Create it.** Tap the preset name, then **New → Worship board**, give it a name and **Save**.
2. **Give it an amp and a cab.** It plays straight away: empty amp and cab
   slots pass audio through, and the drives are built in. It sounds like a real
   rig once you load a *clean or edge-of-breakup* amp capture (`.nam`) into the
   amp block. Add files with Library → upload, or Library → **Browse & select
   a tone** on TONE3000. Then tap the amp pedal → **Choose capture…**. Most
   captures sold as "amp + cab" (or "full rig") already contain the cab, and
   the picker switches the Cabinet IR off for them. Amp-only ("DI", "direct")
   captures need an IR, and the picker loads one with them.
3. **The two drives** are native, zero-latency, anti-aliased overdrive blocks with Drive, Tone, Level and Voicing.
   - **Drive 1 (`od1`)**, *transparent:* a light, always-on-friendly push that keeps your clean tone underneath.
   - **Drive 2 (`od2`)**, *mid boost:* a bass-tight mid hump for rhythm and leads; stack it on Drive 1 for solos.
   - A third voicing, **crunch**, is fuller and asymmetric, with more gain.
   - Level is compensated, so switching a drive on or turning up Drive changes texture, not volume (−1…+3 dB on a guitar signal; tested).
   - **Pedal captures instead:** to use a NAM *pedal* capture (for example one from TONE3000), tap a Drive block, choose **+ Add after → NAM amp**, load the capture, then **Remove** the Drive block.
4. **Chorus** is stereo, with independent L/R modulation; Width spreads a mono guitar into stereo. The OD1 and LD scenes switch it off; turn it on per scene as you like.
5. **Delay** has Sync set to **dotted 1/8**, which the tempo follows.
   - **Tap tempo:** use the **TAP** button in the top bar, the big TAP button in the delay (or tape echo) editor, or a footswitch. Taps under 2 s apart are averaged over the last 5.
   - The tempo is song-wide: changing scenes never resets it.
   - Other note values are 1/4, 1/8, 1/4 triplet and 1/2. **free** uses the Time knob, and a tap then sets the time directly.
   - Spread (15 ms) and the stereo lines keep the repeats wide.
6. **Reverb** is the [ambient reverb](#ambient-reverb-cloud-seed): 30 ms pre-delay, 150 Hz low cut, medium diffusion and a 4.5 s decay, so picking stays clear. The PAD scene turns it into a wash: 12 s decay, a bigger size, full diffusion, more modulation and less low end. To use the hall reverb instead, tap the block, **+ Add after → Stereo reverb**, then **Remove** the ambient block.

Scenes (top bar, or footswitches):

| scene | Drive 1 | Drive 2 | chorus | delay (mix / feedback) | reverb (mix / decay) |
|---|---|---|---|---|---|
| **CLN** | off | off | on | 0.18 / 0.28 | 0.28 / 4.5 s |
| **OD1** | on | off | off | 0.22 / 0.32 | 0.25 / 4 s |
| **LD** (lead) | on | on | off | 0.30 / 0.42 | 0.30 / 5 s, diffusion 0.75 |
| **PAD** (swells) | off | off | on | 0.40 / 0.65 | 0.55 / 12 s, size 0.85, diffusion 1, mod 0.5, low end 0.35 |

Every pedal also has its own footswitch, on the Rig tab and (bigger) on the
Stage tab, so you can step outside the scenes at any time. A scene remembers what you change while it is
active; **Save** writes everything to the preset.

**Footswitches (MIDI).** Set `services.openamp.engine.connectMidi` to your
controller's port (or connect it in the I/O tab). Then on the **MIDI** tab, tap
a target and press the switch. A common 8-switch layout:

| switch | target (MIDI tab) |
|---|---|
| 1–4 | Scene A–D (CLN, OD1, LD, PAD) |
| 5 | Block on/off → `od1` |
| 6 | Block on/off → `od2` |
| 7 | Block on/off → `chorus` (or `delay`) |
| 8 | Tap tempo → `delay` |

Any CC, PC or note message works. CC footswitches use value ≥ 64 as "pressed",
and an expression pedal mapped to a slider (for example `reverb · mix` or
`delay · feedback`) sweeps it.

**Stereo out.** Line out 1 is the left side and line out 2 the right; send
them to FOH or in-ear mixes as a stereo pair. If the desk only takes one line,
use line out 1. Chorus, delay and reverb still work in mono; set chorus Width
below 1 if the mono sum sounds too swirly.

**CPU.** The whole board with *everything on* (two drives, NAM amp, stereo IR,
EQ, chorus, delay, ambient reverb) used 11.0% of the period on average at 64
frames on the dev box (standard A1 amp model), and 7.0% with the real A2
capture. The ambient reverb costs about 1.5 points more than the hall reverb
it replaced, measured back to back (hall: 9.5% / 5.8%). Worst cases in that
run were 20–34%, but other jobs were loading the box at the time; an earlier
quiet run of the hall board peaked at 12.1%. You could swap both drives for NAM
pedal captures and still stay well inside the 40% headroom target; check it on
the laptop with `openamp-soak`.

## Keys mode (Sunday P&W Keys)

Tap **Keys** in the top bar. The first time, OpenAmp creates the **Sunday P&W
Keys** preset from its template (`engine/graphs/keys-worship.json`) and saves
it, so it is in the Presets list from then on. Tap **Guitar** to go back: the
guitar rig comes back exactly as you left it (unsaved tweaks included), and so
does the keys rig the next time. Each mode has its own presets: the preset
list, the ‹ › arrows and "New from template" only show the current mode's. The
tuner button is hidden in keys mode.

Plug a USB MIDI keyboard in and play. With the default
`engine.connectMidi = [ "@hardware" ]`, every physical MIDI source (keyboard,
foot controller) is connected to the engine as it is plugged in, except ALSA's
"Midi Through". The sustain pedal (CC 64), an expression pedal (CC 11) and the
mod wheel (CC 1) work on the built-in pad; the LV2 instruments get the whole
MIDI stream and do what they do with it.

The Sunday P&W Keys rig: four instruments, mixed into one stereo chain.

| block | what | default |
|---|---|---|
| Piano | the Salamander Grand Piano in sfizz if it is in your SFZ folder ([below](#a-real-grand-piano-salamander-in-sfizz)), else mda Piano (LV2), preset "Concert Piano" | on |
| Rhodes | mda ePiano (LV2) | off |
| Pad | OpenAmp's own pad synth: five detuned saws per voice, a sub and an "air" octave, two-stage filter that drifts, slow swell, long release, 16 voices | on, under the piano |
| Organ | setBfree tonewheel organ (LV2) | off |

Then EQ (40 Hz low cut), chorus (for the Rhodes), a dotted-eighth delay with
tap tempo, and the ambient reverb. The four scenes:

| scene | sound |
|---|---|
| PNO | piano with the pad 8 dB under it, short ambience |
| PAD | the pad alone at full level, slower swell, 10 s reverb, more delay |
| RHD | Rhodes with chorus and a little pad |
| ORG | organ with a little pad, no delay |

The levels were balanced in the engine test: a C major chord at velocity 100
comes out at −21 to −22 dBFS RMS on each instrument (the piano's attack peaks
at −4 dBFS).

Every instrument block has **Level**, **MIDI channel** (omni or 1–16),
**Lowest key** / **Highest key** and **Transpose** (±48 semitones). Use them
for splits (pad on the left hand, piano on the right: set the pad's Highest
key to B3 and the piano's Lowest key to C4) or layers on different channels.
The LV2 instruments also have a **Preset** list with the presets their plugin
ships (mda Piano 8, mda ePiano 5, mda JX10 53, including "Very Soft Pad",
"Synth Strings" and "Leslie Organ"). Choosing a preset loads its values, and
the scene keeps them. A note that is held when you switch its block off rings
out over its release instead of being cut.

**+ Add instrument** (under the board in keys mode, or **+ Add after** in any
block's editor) lists the pad and the LV2 instruments the engine can load. A
new instrument joins the others and feeds the same chain. The engine finds
LV2 plugins from `engine.lv2Plugins` (default `mda_lv2`, `setbfree` and
`sfizz-ui`, all in nixpkgs), `~/.lv2` and the system and user profiles.

**Buffer in keys mode.** Keys mode asks PipeWire for 256-frame periods
(5.3 ms at 48 kHz) instead of the guitar's 64. A chord with the sustain pedal
down starts dozens of sampled voices in one period: at 64 frames (1.33 ms)
that occasionally took longer than the period on the Z16 and crackled. The
request is OpenAmp's own (PipeWire's `node.force-quantum` on the engine's
node), so it applies only while OpenAmp runs and other apps keep their
settings. Change it in the I/O tab ("Host buffer (keys mode)": Server, 64 to
1024); each mode remembers its own choice, and Guitar keeps the server's
(`engine.blockSize`) unless you pick one. The I/O tab's **DSP per block**
table shows which block costs what and which one was the slowest each time a
period ran out of time.

**Footswitches in keys mode.** Scenes, block switches and tap tempo map in
the MIDI tab as for guitar. A mapping on a **note** message also fires when
you play that note on the keyboard, so map footswitches to CC or program
change messages (or give the controller its own MIDI channel).

### A real grand piano: Salamander in sfizz

mda Piano is a small sampled piano: fine in a mix, plain on its own. The
engine also hosts **sfizz** (the SFZ sampler, `sfizz-ui` in nixpkgs), which
plays multi-sampled instruments streamed from disk. The free **Salamander
Grand Piano** (a Yamaha C5, 16 velocity layers, CC BY 3.0 by Alexander
Holm) is the one to get. Sample libraries are not in the repo or the Nix
store: download it once yourself.

```sh
mkdir -p ~/Music/sfz && cd ~/Music/sfz
curl -LO 'https://freepats.zenvoid.org/Piano/SalamanderGrandPiano/SalamanderGrandPiano-SFZ+FLAC-V3+20200602.tar.gz'   # 707 MiB
tar xzf SalamanderGrandPiano-SFZ+FLAC-V3+20200602.tar.gz && rm SalamanderGrandPiano-SFZ+FLAC-V3+20200602.tar.gz
```

(48 kHz / 24-bit FLAC, about 1.2 GB unpacked. Other versions are on
[freepats](https://freepats.zenvoid.org/Piano/acoustic-grand-piano.html).)

- **New keys rigs** made from the Sunday P&W Keys template take the
  Salamander for their Piano block when it is in the SFZ folder, at Level
  0 dB (it comes out as loud as the other instruments). A rig you already
  saved keeps mda Piano: make it again with Presets → New from template, or
  change the block as below.
- **Any sfizz block:** + Add instrument → sfizz, then in its editor **Choose
  SFZ…** lists every `.sfz` in the SFZ folders (`control.sfzDirs`, default
  `~/Music/sfz`, searched 4 levels deep; **Rescan** after adding files). The
  tile shows the instrument's name, or "file missing" if it was moved. The
  Salamander folder has two: the original and a "Retuned" version (by
  Markus Fiedler); try both.
- sfizz's own controls are knobs and lists: Polyphony (default 64 voices),
  Oversampling, Preload size, tuning. It reads the samples in the
  background: the first notes after loading can be silent for a moment.

Measured here with the FLAC Salamander: 641 samples, the SFZ parses in
0.12 s; a C major chord at velocity 100 is −22.7 dBFS RMS (peak −4.6 dBFS)
at Level 0 dB; 78 µs average and 343 µs worst DSP time per 64-frame block
(1.33 ms at 48 kHz) on the dev box; no allocations on the audio thread.

## Ambient reverb (Cloud Seed)

The **Ambient reverb** block (`ambient`) is for huge, soft, modulated tails:
swells, pads and "cloud" sounds. It is a port of
[Cloud Seed](https://github.com/GhostNoteAudio/CloudSeedCore), an open-source
(MIT) algorithmic reverb by Ghost Note Audio. OpenAmp's version is not made or
endorsed by Ghost Note Audio. It isn't a clone of any hardware pedal either,
but it aims at the same kind of sound as the big ambient "cloud" settings on
modern reverb pedals.

How it works, per side (left and right use different internal tunings, so a
mono guitar comes out wide):

```
low cut ─► pre-delay ─► early diffuser (8 modulated allpasses)
        ─► 8 parallel feedback lines: modulated delay ─► 4 modulated allpasses ─► low shelf ─► high shelf ─┐
                                      ▲────────────────────────────── feedback ◄───────────────────────────┘
```

| control | range | what it does |
|---|---|---|
| Mix | 0–1 | dry/wet; 0 is bit-for-bit the dry signal |
| Decay | 0.5–30 s | time for the tail to fall 60 dB in the mids (measured within 5%) |
| Size | 0–1 | length of the lines (25–300 ms) and diffusers; changes glide instead of clicking |
| Diffusion | 0–1 | how much the allpasses before and inside the loop smear the sound: low is grainy, with audible early repeats; high is a smooth swell |
| Pre-delay | 0–500 ms | gap before the reverb starts |
| Mod depth / Mod rate | 0–1 / 0.05–4 Hz | slow pitch movement in the tail, which keeps long decays lush instead of metallic |
| Low end | 0–1 | how long the lows ring compared with the mids (0: about 15% as long; 1: as long) |
| Damping | 1–16 kHz | above this the tail decays about three times faster, so it darkens as it fades |
| Low cut | 20–600 Hz | high-pass on the reverb input |

Turning up Decay mostly lengthens the tail: the wet level only rises about
4 dB from 1 s to 30 s (tested). Changes from the original Cloud Seed:

- Feedback runs per sample. Cloud Seed feeds a whole block back, so its decay
  changes with the host buffer size; here the output is identical at any
  buffer size (tested).
- The decay time includes the allpass delays inside the loop, and the two
  shelves are set from decay targets rather than fixed dB cuts.
- Its 45 raw parameters are folded into the pedal-style controls above, and
  the multitap early-reflection stage is left out.
- Everything is allocated in `prepare`; nothing allocates on the audio thread.

## Scarlett 2i2 routing, ports and Direct Monitor

Signal routing:

- **Input:** Scarlett input 1, with the INST button on and the gain set so the halo stays green. You can also use input 2 (`--input 2` / `scarlett.guitarInput = 2`).
- **Into the engine:** the Scarlett input feeds engine `in_1`.
- **Out of the engine:** engine `out_1` goes to line out 1 and `out_2` to line out 2.

The 2i2's headphone output is a hardware copy of line outs 1/2, so headphones
hear the same stereo rig. It is not a separate bus; see
[Limitations](#limitations). Mono chains feed both outputs; stereo chains
(stereo IR, delay, reverb, or two amps, as in the `dual-amp` template) keep L
and R independent all the way through.

Autoconnect uses regular expressions, so the device's serial number and
PipeWire's port naming don't matter:

| engine port | default target |
|---|---|
| `openamp:in_1` | `~Scarlett.*:capture_(FL\|AUX0)$` (input 1) |
| `openamp:out_1` | `~Scarlett.*:playback_(FL\|AUX0)$` |
| `openamp:out_2` | `~Scarlett.*:playback_(FR\|AUX1)$` |

Autoconnect runs again whenever ports appear, so you can plug the interface in
after OpenAmp has started.

**These are only the defaults: the routing you last used wins.** The engine
remembers what each of its ports is connected to, whoever made the connection
(the I/O tab, qpwgraph, `pw-link`), in `~/.local/state/openamp/routing.json`.
After a restart, a reboot or re-plugging, every port that has been routed once
goes back to its remembered connections; the defaults above only apply to a
port that never was. Re-routing replaces what is remembered (moving the
outputs to a headphone amp, then back to the Scarlett, sticks either way).
Unplugging a device does not count as re-routing: it is reconnected when it
comes back. To return to the defaults, stop the engine, delete `routing.json`
and start it again. `openamp-ctl status` shows what is remembered.

To find the real names on your machine:

```sh
aplay -l; arecord -l                         # is the 2i2 there? ("Scarlett 2i2 USB")
pw-jack jack_lsp -p                          # JACK view of all ports (+ properties)
pw-jack jack_lsp -c openamp                  # what the engine is connected to
openamp-ctl ports                            # same, as JSON, via the engine
pw-cli ls Node | grep -i -A3 scarlett        # PipeWire node names
wpctl status                                 # devices, profiles, default sinks
amixer -c USB scontrols                      # the 2i2's mixer controls (Direct Monitor etc.)
```

If the names differ, route by hand in the I/O tab or with qpwgraph (it is
remembered), or change the defaults with `services.openamp.engine.connectInputs`
/ `connectOutputs` (`--connect-in` / `--connect-out`).

**Direct Monitor must be off.** Otherwise you hear the dry guitar on top of the
amp. Press the front-panel Direct Monitor button so that its LED is off, or set
`scarlett.directMonitorOff = true`. That option runs a best-effort user oneshot,
`amixer -c USB cset name='Direct Monitor Playback Switch' off`. Check the control
name with `amixer -c USB scontrols` first, because it depends on kernel and
firmware.

## Latency and PipeWire tuning

The engine adds no algorithmic latency:

- NAM is sample-by-sample, and the Drive blocks' anti-aliased clipper adds half a sample (10 µs).
- The IR convolver is uniformly partitioned at the engine block size, which adds zero latency.
- Host buffers that are multiples of the block are sub-blocked bit-exactly.
- The only latency is PipeWire's period on input and on output, plus the USB and converter delays.

| block @ 48 kHz | period | expected round trip (estimate, not yet measured) |
|---|---|---|
| 32 | 0.67 ms | ≈ 3–4.5 ms |
| 64 (default) | 1.33 ms | ≈ 4–6 ms |
| 128 | 2.67 ms | ≈ 7–9 ms |

Tuning is scoped to OpenAmp. System-wide PipeWire defaults are not touched:

- **The engine's own quantum:** the engine asks for its quantum the way `pw-jack -p` does, through `PIPEWIRE_QUANTUM` and `PIPEWIRE_LATENCY` in its service environment only. While OpenAmp runs, PipeWire runs the graph at the smallest quantum any active client requests. Other apps keep working; they just run at 64 frames while the amp is on.
- **Scarlett-only WirePlumber rule** (`scarlett.tuneDevice`, on by default): fixed 48 kHz, no suspend-on-idle (which avoids a pop when you start playing), and `api.alsa.headroom = 0`. It matches the Scarlett's node names only.
- **Optional Pro Audio profile** (`scarlett.proAudioProfile`): uses the `AUX0`/`AUX1` ports with no channel mapping. The default regexes match both namings.
- **Manual overrides for testing** (runtime only, reset on PipeWire restart):

  ```sh
  pw-metadata -n settings 0 clock.force-rate 48000
  pw-metadata -n settings 0 clock.force-quantum 64     # 0 = back to automatic
  pw-top                                               # live quantum, rate, ERR (xrun) column per node
  ```

**Realtime:** `realtime.enable` (default on) turns on rtkit and gives the `audio`
group rtprio 95 and unlimited memlock through PAM. This is the standard desktop
mechanism that PipeWire itself uses. The engine also locks its memory
(`mlockall`) and flushes denormals to zero on its audio thread.

**`realtime.specialisation`** is off by default and justified only by data. It
adds an extra boot entry, `openamp-live`, with `threadirqs` and the
`performance` CPU governor; the normal boot entry is unchanged. Use it only if
the 60-minute test below shows xruns on the normal entry. It does not disable
CPU mitigations, Secure Boot, firewalls or any other protection.

## Module options

All options are under `services.openamp`. Defaults are shown.

| option | default | meaning |
|---|---|---|
| `enable` | `false` | enable OpenAmp |
| `user` | — (required) | the desktop user whose session runs it; the services are bound to this user (`ConditionUser`) |
| `autoStart` | `true` | start with the user session (else `systemctl --user start openamp-control`) |
| `desktopEntry` | `true` | an "OpenAmp" entry in the app launcher (fuzzel, rofi, GNOME...): starts the services if needed and opens the UI in its own window (Chromium-family `--app`), else the default browser |
| `engine.backend` | `"jack"` | `jack` (PipeWire's JACK, or a real jackd) or `virtual` (no hardware: demos, CI, VM tests) |
| `engine.sampleRate` | `48000` | rate the engine runs the PipeWire graph at. Set it to a fixed-rate interface's own rate (e.g. `44100` for a Mooer GE150 Pro Li); NAM captures then run at their 48 kHz training rate behind a resampler (~0.6 ms), and the rate is added to PipeWire's allowed rates. A rate change while running restarts the engine |
| `engine.blockSize` | `64` | `32`, `64`, `128` or `256`; engine block and the PipeWire quantum requested for the engine only (keys mode asks for 256 instead, changeable per mode in the I/O tab) |
| `engine.jackClientName` | `"openamp"` | JACK client name |
| `engine.connectInputs` | Scarlett input regex | default sources per engine input (the last-used routing wins); `~` prefix = regex, `\|` joins several |
| `engine.connectOutputs` | Scarlett line outs 1/2 | default destinations per engine output (the last-used routing wins) |
| `engine.connectMidi` | `[ "@hardware" ]` | MIDI sources (keyboards, foot controllers) for `midi_in`. Unlike audio, MIDI sources add up: every port the specs match, plus the ones you connected last time. `~regex` = every matching port; `@hardware` = every physical MIDI source except "Midi Through"; `[]` = only what you connect yourself |
| `engine.lv2Plugins` | `with pkgs; [ mda_lv2 setbfree sfizz-ui ]` | LV2 plugin packages the engine can host (keys-mode instruments); `~/.lv2` and the profiles are searched too |
| `engine.march` | `null` | build the engine with `-march=…` (e.g. `x86-64-v3`; local rebuild). `x86-64-v3` or higher turns on the A2 planar kernels (about 3× faster A2 amps) |
| `engine.extraArgs` | `[]` | extra `openamp-engine` flags |
| `control.listen` | `"127.0.0.1"` | bind address; non-loopback requires `remoteAccess` + `tokenFile` (assertion) |
| `control.port` | `8484` | UI/API port |
| `control.remoteAccess` | `false` | explicit opt-in for other devices; token required |
| `control.tokenFile` | `null` | file with the remote token (≥ 16 chars); keep it out of the Nix store (warning if not) |
| `control.allowHosts` | `[]` | extra accepted `Host:` names (DNS-rebinding protection) |
| `control.openFirewall` | `false` | open `port` (only with `remoteAccess`; assertion) |
| `control.publicUrl` | `null` | base URL for the TONE3000 OAuth redirect (default `http://localhost:<port>`) |
| `control.sfzDirs` | `[ "~/Music/sfz" ]` | folders searched for SFZ instruments (sfizz's "Choose SFZ…"); `~` is the user's home |
| `control.extraArgs` | `[]` | extra `openamp-control` flags |
| `tone3000.clientIdFile` | `null` | your TONE3000 OAuth client id file; enables tone import |
| `scarlett.enable` | `true` | default routing for a Scarlett 2i2 (3rd gen) |
| `scarlett.guitarInput` | `1` | which input the guitar is in (`1` or `2`) |
| `scarlett.tuneDevice` | `true` | Scarlett-scoped WirePlumber rule (48 kHz, no suspend, headroom 0) |
| `scarlett.proAudioProfile` | `false` | put the 2i2 in PipeWire's Pro Audio profile |
| `scarlett.directMonitorOff` | `false` | best-effort `amixer` oneshot at login to switch Direct Monitor off |
| `realtime.enable` | `true` | rtkit + `@audio` rtprio 95 / memlock unlimited via PAM (effective from the next login) |
| `realtime.addUserToAudioGroup` | `true` | add `user` to `audio` |
| `realtime.specialisation` | `false` | extra `openamp-live` boot entry: `threadirqs` + performance governor |

These assertions are enforced at evaluation time:

- A non-loopback `listen` requires `remoteAccess`.
- `remoteAccess` requires a `tokenFile`.
- `openFirewall` requires `remoteAccess`.
- The `jack` backend requires PipeWire.

Both services run with `NoNewPrivileges`, `LockPersonality` and
`RestrictNamespaces`. The control service also runs with `RestrictRealtime` and
a restricted set of address families.

## Architecture

```
 Scarlett in ─► PipeWire (JACK API) ─► openamp-engine (C++20, RT thread)                 ┌──────────────┐
                                        Engine::process ─► CompiledGraph (topo order)    │ touch UI     │
 Scarlett out ◄──────────────────────── nodes: input gate drive nam ir eq gain pan chorus │ effect/ui    │
                                               delay reverb ambient lv2 output(clip, DC) │ (browser)    │
                                            ▲ lock-free: atomics, SPSC queues, retire  └──────▲───────┘
                                            │                                                 │ HTTP + WebSocket
                                   control thread(s) ◄── Unix socket, NDJSON ──► openamp-control (Node 24, Effect-TS)
                                   graph build, model/IR loads, JACK ports        presets/scenes, library, MIDI map,
                                                                                  TONE3000, session restore, security
```

**Engine** (`engine/`). Its real-time rules are checked by tests:

- **What the audio thread does:** it only reads atomics and pops SPSC queues. It never allocates, locks or does I/O. `rt_allocations` in telemetry counts any heap allocation made on the audio thread (a global `operator new` hook inside `RtScope`). Tests and the integration run assert that it is 0.
- **Building and swapping graphs:**
  - A graph change is compiled off-thread: nodes are built and prepared, and models and IRs are loaded and prewarmed.
  - The compiled graph is handed over through an atomic pointer, with a 6 ms fade-out/fade-in around structural swaps.
  - Unchanged nodes are reused, so their state carries over.
  - Old graphs and nodes are freed on the control thread (`RetireQueue`).
- **Hot swaps:** model and IR swaps crossfade inside the node (`SlotSwapper`), with no graph swap. Bypass crossfades, and parameters are smoothed.
- **Host buffer sizes:** a buffer that is a multiple of the block is sub-blocked. Any other size is silenced and triggers an automatic rebuild at the new size, so PipeWire can change the quantum underneath the engine.
- **Safe startup:** output is silent until a graph exists, then muted for 300 ms (prewarm/settle), then faded in over 200 ms. The output node has a DC blocker and a safety clipper (hard by default, at ±1.0); it counts overs before clipping.
- **NaN/Inf containment:** every node's output is checked. Non-finite samples become silence before they reach a downstream feedback state (delay or reverb lines, the DC blocker) or the DAC, and they are counted (`non_finite` in telemetry).
- **Bounded gain and IR length:** NAM loudness normalisation is limited to ±18 dB, and IRs are truncated at 2 s, which keeps the convolution cost bounded at 32 frames.
- **Transactional graph changes:** a graph is swapped in only at a host-period boundary, and only if its block divides the period. A rejected `set_graph` leaves the live parameters untouched. A rebuild changes the engine's block size only once the new plan exists. An asset that no longer loads becomes a warning (that block stays empty) instead of silencing the rig. A host buffer size that cannot be served is reported once and is not retried in a loop.
- **Telemetry** (30 Hz): DSP average and maximum per window, load percentage and histogram, xruns, deadline misses, bad block sizes, RT allocations, per-node and per-channel peaks and clips, per-node DSP time (average and worst per window, peak and overrun blame until `reset_dsp`), plus the JACK-reported port latency.
- **Backends** (`backend.h`):
  - **JACK:** PipeWire or jackd. Regex autoconnect, rerun on hotplug. MIDI in. Exit code 3 if the server goes away, so systemd restarts the engine.
  - **Virtual:** wall-clock-paced synthetic or WAV input, optional recording.
  - **Offline:** `openamp-render`, through the same `Engine::process`.
- **Control protocol:** NDJSON over a 0600 Unix socket.
  - Commands: `ping`, `status`, `telemetry`, `subscribe` (telemetry/graph/MIDI events), `get_graph`, `describe`, `catalog`, `set_graph`, `set_param`, `set_params` (atomic batch, used for scenes), `set_bypass`, `mute`, `load_asset`, `inspect`, `ports`, `connect`, `lv2_list`, `rebuild`.
  - Use `openamp-ctl raw '{"cmd":"…"}'` to try them.
- **Graph format** (`engine/graphs/*.json`): `{"meta":{…}, "nodes":[{"id","type","config","params","bypass","asset"}], "edges":[{"from":"amp:0","to":"cab:0","gain_db":0}]}`. Fan-out and summing are allowed, cycles are rejected, and templates may use `${ENV}` and relative asset paths.

**Control service** (`web/src/server`) is Effect services and layers on
`@effect/platform-node`:

- **`EngineClient`:** a socket client with reconnect, request timeouts and a pub/sub of engine events.
- **`Rig`:** the single source of truth for UI state. It runs every RPC under a semaphore.
  - The RPCs are `SetParam`, `SetBypass`, `Mute`, `InsertNode`, `RemoveNode`, `MoveNode`, `SetGraph`, `AssignAsset`, `LoadPreset`, `NewPreset`, `SavePreset`, `DeletePreset`, `SelectScene`, `StoreScene`, `DeleteLibraryItem`, `ImportPath`, `Tone3000Login/Logout/Import`, `MidiLearn`, `MidiAdd`, `MidiRemove`, `ListPorts`, `Connect`, `Rebuild` and `DismissNotice`. All are Schema-validated (`web/src/shared/protocol.ts`).
  - Chain edits are pure functions (`graphOps.ts`): channel-aware splice and bridge, cycle checks, layout.
  - It autosaves the session. When the engine restarts it restores the last rig, including live parameters.
  - Files are written atomically (tmp + fsync + rename); corrupt JSON is moved aside, not trusted.
- **HTTP** (`http.ts`):
  - Endpoints: `GET /api/state`, `POST /api/rpc`, `POST /api/library` (upload), `GET /api/ws` (state and telemetry frames), `/tone3000/callback`, `/login`, `/healthz`, and the static UI.
  - The request guard rejects unknown `Host:` headers (DNS rebinding, 421).
  - Writes require `X-OpenAMP: 1` and a matching `Origin`, which covers CSRF on writes and WebSockets.
  - Remote peers need the token (HttpOnly SameSite=Lax cookie, or `Authorization: Bearer`). Uploads are size-limited, and asset names are sanitised into the state dir.
- **TONE3000** (`tone3000.ts`): OAuth 2 Authorization Code + PKCE (S256) with a `state` check. Tokens are stored in `tone3000.json` (0600) in the state dir, and models are downloaded into the library with attribution.

**UI** (`web/src/ui`) is an `effect/ui` component: model, messages, `update`
and `view`, `Query.StreamService` for live state and telemetry,
`Command.Service` for RPCs and uploads. It is dark, high-contrast and
touch-first: every control is at least 48 px, with large sliders and footswitch
toggles.

## Tests and results

```sh
nix flake check -L                         # everything below except the hardware tests
nix build .#checks.x86_64-linux.engine -L  # C++ unit tests (ctest), incl. reference WAV + stress
nix build .#checks.x86_64-linux.web -L     # typecheck + vitest
nix build .#checks.x86_64-linux.integration -L   # jackd (dummy) + engine + control end-to-end
nix build .#checks.x86_64-linux.nixos-module -L  # NixOS VM test of the module
# in `nix develop`: cmake -S engine -B engine/build -G Ninja && cmake --build engine/build && ctest --test-dir engine/build
#                   cd web && npm ci && npm run typecheck && npx vitest run
```

Coverage:

- **Engine** (107 test cases / 2,663 assertions, all passing, plus one that needs a sample library; the 44 cases before the pedal blocks were also run clean under AddressSanitizer + UBSan):
  - **Real-time and swaps:** SPSC and retire queues. RT allocation counting. Silence until a graph exists, then startup mute and fade-in. Structural swaps that are click-free and allocation-free. Rebuilds that keep live parameter, bypass and asset changes.
  - **Host buffer handling:** bit-exact sub-blocking. Bad host blocks are silenced and trigger a rebuild. A running engine adopts the rebuilt plan.
  - **Remembered routing:** a never-routed port keeps its default; re-routing replaces the memory (also while the old device is unplugged); an unplugged device is kept, also beside a mirror; a deliberate disconnect is remembered, down to "nothing"; the file round-trips, and messy or broken files are cleaned up or ignored.
  - **Signal correctness:**
    - Stereo independence: there is no bleed between per-output chains.
    - The NAM node's output equals NeuralAmpModelerCore's output exactly.
    - Every upstream example model (A1, A2 slimmable, LSTM) loads and runs allocation-free.
    - Model hot-swaps crossfade without clicks.
    - IR swaps and resampling work.
    - The delay and the output safety clipper behave as specified.
  - **Deterministic reference render** against `engine/tests/data/ref_fx.wav`.
  - **NAM at other engine rates:** on a 44.1 kHz engine a 48 kHz capture runs at 48 kHz behind the Lanczos resampler (27 samples of latency); its output matches the offline-resampled 48 kHz reference (correlation 0.992, against 0.932 running the model unresampled at 44.1 kHz), and every upstream example model runs allocation-free at 44.1 kHz. At the model's own rate there is no resampler.
  - **Poly octave:** on notes from low E to E6 each voice (−2, −1, +1, +2) puts the note where it belongs within 4 dB of its level with the played pitch 20 dB down; a G major triad comes out an octave down (and up) with each note within 5 dB; a bend with vibrato across several bands has no clicks in any voice; the fast note-start bank gets the −1 / +1 octaves to full level within 10 ms (at least 5 ms sooner than without it) with no dip deeper than 4 dB, and leaves a held chord exactly as the accurate bank has it; Dry alone is the input exactly; Attack swells the octaves in; no allocations.
  - **Tape echo:** the echo lands at Time (and at the synced note value) within a few samples; all three heads play at 1/3, 2/3 and 1 of Time with nothing between; every repeat is darker than the last, an old tape much darker than a fresh one; wow & flutter move a 1 kHz echo's period by tenths of a sample (none with it off); at 110 % Repeats it keeps going after 4 s, stays under 1.2 and settles lower with more Saturation, while 60 % dies away; changing Time glides at 0.5x to 1.5x speed with no clicks; Mix 0 is the dry signal exactly; no allocations.
  - **FET compressor:** unity 20 dB under the threshold; 20 dB over takes ~15 dB off at 4:1 and ~19 dB at 20:1; all-buttons gets quieter when pushed harder; a 20 ms attack lets a note's first 2 ms through at over twice the level of the fastest; release lasts longer after 1 s of compression than after 30 ms; Mix 0 is the dry signal exactly; gain reduction is metered; no allocations.
  - **NAM phase invert:** output is exactly the negated normal output, and flipping it mid-note doesn't click.
  - **NAM level calibration:** with Interface level equal to the capture level it is bit-identical to no calibration; 6 dB hotter equals +6 dB of input gain; models without the field are untouched; a pedal capture's output is moved by output level − interface level and skips loudness normalisation.
  - **Ambient reverb:** measured RT60 within 5% of Decay (2 s and 6 s), uncorrelated L/R tails (correlation 0.003), high diffusion lowers the attack's crest factor from 20 to 5.7, Low end changes the 100 Hz decay by 32 dB at 2 s, wet level within 4 dB from 1 s to 30 s decay, mix 0 is bit-transparent, identical output at buffer sizes 32 and 256, one connected input feeds both sides, and jumping every control to its extremes while playing stays finite and click-free. It is also in the stress chain.
  - **Tuner:** open-string pitches from low B (61.7 Hz) to E5 at 44.1, 48 and 96 kHz, each with a weak fundamental (the usual octave-error trap), read to within 0.5 cent; a stiff string with sharp upper partials stays within 4 cents. Silence and loud noise give no note. Note names and cents (A4 = 440 Hz). A first frame alone, or a stray frame (octave slip, dropout), never reaches the display; a new note shows one frame later. The input tap keeps the newest samples in order across wrap-around and ignores audio from before the tuner went on. In the engine, tuner mode reports A2 −12 cents for a note tuned 12 cents flat, mutes the output without touching the user's mute, allocates nothing on the audio thread, and is audible again once off; at 96 kHz it reads low E +7 cents from the decimated copy.
  - **Pedal blocks:** Drive is level-compensated on a guitar signal, gains harmonics with drive, crunch is asymmetric (even harmonics), mid boost tilts toward the mids, and aliases sit about 40 dB below the signal. Chorus at mix 0 is transparent and makes a mono input stereo. Delay sync puts a dotted eighth at 100 BPM exactly at 450 ms. Every template in `engine/graphs` builds with real assets and plays finite audio within ±1.0 with all blocks on.
  - **Regression tests for the review findings:** graph handoff only at period boundaries, and only for plans that fit; invalid rebuild sizes; rebuild with a vanished asset; rejected graphs leave live parameters alone; NaN/Inf containment; bounded NAM normalisation.
  - **Keys:** MIDI reaches instruments sample-accurately (a note at frame 200 of a 256-frame period with 64-frame blocks starts exactly there); switching an instrument off while a key is down rings the note out over its release with no step, then silence, and nothing hangs when it comes back. The MIDI zone keeps a note-off with its note when Transpose changes in between, filters channel and key range, and its all-notes-off ends what is held, then sustain and notes on every channel. The pad plays the note it is given (a semitone away is 25 dB down), chords, Transpose; Swell, Release, the sustain pedal and expression (level ∝ value²) do what they say; 20 notes on 16 voices steal without clicks; stereo; no allocations. The LV2 host: mda ePiano plays middle C from MIDI, presets load by name and through the Preset choice, Transpose and the key range apply; setBfree's organ starts through the LV2 worker and plays; no allocations. sfizz loads an SFZ given as the block's file (a sample with its key centre on middle C, played as E4, comes out at the transposed pitch 25 dB above the others), its lists (Polyphony) are choices, a missing file is reported and a plugin that loads no files refuses one. With `OPENAMP_TEST_SFZ=<file.sfz>` a further test loads a real instrument and reports load time, level and DSP time (the Salamander numbers above). The Sunday P&W Keys template plays each instrument from MIDI with no allocations, peaks under −3 dBFS and every instrument within 6 dB of the others.
  - **Interfaces:** LV2 hosting (swh plugins; mda, setBfree and sfizz instruments). The control socket (commands, errors, 0600 permissions; `host_buffer` reaches the backend, or is refused by one without buffer control; `reset_dsp`).
  - **DSP per block:** every block reports its average, worst and peak time per call (a reverb costs more than an EQ); a telemetry read takes the window values and leaves the peak until reset; a period over its deadline is blamed on the block that took the most of it, an on-time one on none.
  - **Stress:** a free-running audio thread against a control thread. It sweeps every parameter to its min/max, flaps bypass and mute, hot-swaps models and IRs, applies random structural graphs and rebuilds. One run came to ≈ 750k blocks, 51 structural swaps, 226 asset swaps and 13.9k parameter writes, with 0 RT allocations, no NaN/Inf, and |out| ≤ 1.0.
- **Web** (92 tests):
  - **I/O tab:** the host buffer row shows the current mode's choice (keys: 256 until changed) and is hidden on a backend without buffer control; choosing one sends `SetHostBuffer`; the DSP table lists the blocks blamed for overruns first, then by peak, and Reset sends `ResetDsp`.
  - **SFZ instruments:** names from file names ("Salamander Grand Piano V3"), the folder setting (`~` expanded, repeatable), patterns, a template taking its preferred instrument when the file is there and keeping its own when not; an sfizz tile shows the instrument, "no SFZ file" or "file missing"; Choose SFZ… lists the files and sends `SetNodeFile` for the block.
  - **Keys mode:** adding an instrument alongside the others (a mono one feeds both sides; the first one in a guitar rig goes where the input feeds); which mode a rig is for; note names (C4 = 60) and ±semitones; an instrument tile shows its preset ("Concert" on the Piano block) or its key range; the toggle sends `SetMode`; the preset arrows only step through the current mode's presets; no tuner button in keys mode; "+ Add instrument" lists the pad and the LV2 instruments; long choice lists (the 53 JX10 presets, the 17 MIDI channels) are drop-down lists.
  - **Pedalboard and knobs:** dragging a knob 44 px up adds 20 % (5 % with Shift), jitter under 4 px sends nothing, a tap without a turn opens the knob's options, a drag whose knob disappears (tab, block or preset change) is dropped; per-scene values are marked and the active scene is read from the live rig (its stored copy only updates when you switch away); scene summaries; which blocks get stage footswitches; mono vs stereo wiring; tile values (the delay's synced echo time); the compressor's ratio, tile values and gain-reduction meter; the octave's voices subtitle; the tape echo's tile (echo time, heads or note value), its echo graph with several heads, tap tempo finding it and its tempo kept out of scenes, Repeats past 100 % shown as a percentage.
  - **Capture picker:** reading gear type, maker and calibration (clamped like the engine) from capture metadata; word search and filters; grouping by amp and maker; the IR suggestion for an amp-only capture; loading amp + IR as one `AssignAssets` step, switching a running Cabinet IR off for an amp + cab capture or "No IR", plain loads, favourites; the sheet's search, filters and the "no cab" explanation.
  - **Stage and tuner:** the stage screen's scenes, footswitches and TAP; number keys, A–D only for scenes that exist, T and preset stepping (with wrap-around); the tuner's note, needle and in-tune state (never "−0"), the strip under the top bar and the stage card.
  - **Everything before:** model info (capture level, calibration, what the capture includes), graph operations (including stereo spread on insert), tap tempo (averaging, restart after a pause, clamping), template scenes, tempo kept out of scenes, the TAP button and echo-time readout, config and request guard (loopback default, DNS rebinding, CSRF, origin, token, unknown peer treated as remote), template expansion, PKCE, the TONE3000 token being sent only to tone3000.com over https, the UI page always being sent fresh after an update (no stale blank page), and UI update/view stories (happy-dom).
- **Integration** (`tests/integration.sh`, also a flake check):
  - Real jackd with the dummy driver, regex autoconnect, and the security HTTP codes.
  - Remembered routing: a re-routed output and a client that goes away are remembered; after an engine restart the re-routed output beats its configured default, and the client is reconnected when it comes back.
  - A chain edit and a parameter change through the UI API.
  - `AssignAssets` (the picker's one-step load) applies its switches and writes them into every scene (a scene change doesn't undo them), and rejects the whole request, changing nothing, if a block or library item is unknown (an engine failure part-way restores the files already swapped); `SetFavourite` refuses a missing item.
  - MIDI note → scene, with the MIDI source hot-plugged.
  - Keys mode: the toggle creates and saves Sunday P&W Keys; the hot-plugged MIDI source plays the piano (mda) and, in the ORG scene, the organ (setBfree, through the LV2 worker) through JACK with no allocations; with an SFZ named like the Salamander in the SFZ folder, a new rig from the template plays it in sfizz from MIDI, no allocations; keys mode switches jackd to 256-frame periods and the organ reports its DSP time; Guitar brings back the guitar rig with its inserted block and the 128-frame periods it had.
  - `jack_bufsize` 64→32 triggers an automatic rebuild, then 128 is served by sub-blocking.
  - `rt_allocations` stays 0.
  - The engine is killed and restarted, and the session (with the inserted block) is restored.
- **NixOS VM test** (`nix/vm-test.nix`, 3 VMs):
  - The user services start, and the engine connects.
  - The UI listens on 127.0.0.1 only. The socket, runtime and state dirs are private.
  - A UI RPC changes the engine's parameter.
  - An engine restart reconnects and restores the rig.
  - A remote opt-in host returns 401 without the token, and accepts it with the token.
- **aarch64:** the packages and a NixOS system using the module (with `scarlett` and `specialisation`) evaluate for `aarch64-linux`. No aarch64 build was run (no builder available).

### Benchmark results (dev box, not the laptop)

These numbers come from `openamp-bench` on the dev box (AMD Ryzen 9 8945HS: Zen 4,
same Phoenix-class core as the Z16's 7940HS) using the portable
(`-march` default) Nix build, 48 kHz, 10 s per block size, without RT
priority on a shared machine. Max and p99.9 are therefore pessimistic. The
figures are the share of the real-time budget for one period; 100% = xrun.
`rt-alloc` was 0 in every run.

| graph (model) | block | mean % | p99 % | p99.9 % | max % |
|---|---|---|---|---|---|
| NAM only (standard A1 WaveNet) | 32 / 64 / 128 | 8.7 / 8.7 / 8.7 | 14.7 / 14.4 / 12.7 | 17.2 / 20.3 / 20.6 | 23.4 / 24.1 / 24.5 |
| NAM only (real-world A2 capture) | 32 / 64 / 128 | 4.8 / 4.7 / 4.2 | 9.3 / 9.8 / 9.1 | 15.7 / 14.2 / 10.5 | 20.7 / 18.5 / 12.5 |
| NAM + stereo IR + delay + reverb (standard A1) | 32 / 64 / 128 | 10.0 / 9.9 / 8.9 | 17.2 / 21.9 / 13.3 | 23.9 / 25.7 / 22.0 | 37.5 / 29.8 / 24.1 |
| NAM + stereo IR + delay + reverb (A2) | 32 / 64 / 128 | 5.9 / 5.1 / 4.5 | 7.0 / 6.2 / 5.2 | 8.0 / 7.6 / 5.6 | 9.8 / 9.7 / 6.1 |
| **dual NAM** + 2 IRs (2× standard A1) | 32 / 64 / 128 | 18.9 / 17.8 / 17.0 | 22.9 / 21.1 / 19.5 | 25.8 / 22.9 / 20.9 | 29.3 / 24.8 / 23.0 |
| **dual NAM** + 2 IRs (2× A2) | 32 / 64 / 128 | 11.6 / 9.8 / 8.9 | 25.1 / 12.0 / 11.3 | 33.1 / 15.7 / 11.3 | 74.2* / 17.0 / 14.5 |

\* This is a single scheduling outlier at 32 frames on a non-RT shared box. Its p99.9 is 33%.

Against the 40%-headroom target (load < 60%), dual NAM at 64 frames peaks at
about 25% of the period on this class of CPU. On the dev box that leaves
roughly 75% headroom, with room for 32 frames. The laptop has to confirm this
with the soak test below, under real PipeWire scheduling.

### NAM speed: the A2 planar kernels

NeuralAmpModelerCore is built with the A2 "planar" kernels added
(`nix/patches/nam-a2-planar.patch`, MIT, from
[rikkus/OptimisationWorkOnNeuralAmpModelerCore](https://github.com/rikkus/OptimisationWorkOnNeuralAmpModelerCore/tree/x86_64-a2-planar);
the ARM part is under review upstream as
[NeuralAmpModelerCore#313](https://github.com/sdatkinson/NeuralAmpModelerCore/pull/313)).
They replace NAM's A2 fast path where they can run: x86_64 built for AVX2+FMA
(`engine.march = "x86-64-v3"` or higher) and every 64-bit ARM build. Anywhere
else they compile to nothing and NAM is unchanged.

Measured on the dev box (Ryzen 9 8945HS, 64-frame blocks, two TONE3000 A2
captures), per amp:

| Build | A2 full | A2 small (`slim` < 0.5) |
|---|---|---|
| Portable (A2 fast path, SSE2) | 54 µs | 22 µs |
| `x86-64-v3`, A2 fast path | 36 µs | 15 µs |
| `x86-64-v3`, planar kernels | 16 µs | 2.4 µs |

Output against the portable build: within -130 dB (the same as just building
for AVX2/FMA, which rounds differently). On ARM (emulated Cortex-A76) the
planar output is bit-identical to the A2 fast path. A whole worship rig (three
A2 captures, octave, reverb, all on) went from 20 % to 11 % of the 64-frame
budget.

Reproduce:

```sh
OPENAMP_MODEL=my.nam OPENAMP_MODEL_B=other.nam OPENAMP_IR=cab.wav \
  nix run .#bench -- --graph engine/graphs/dual-amp.json --blocks 32,64,128 --seconds 20
```

Add `--per-node` to list each block's mean and max time and its share of the
callback. On the worship board (standard A1, 64 frames) the amp model is about
78% of the work, the reverb about 12% and the cab IR about 6%. The rest is
under 2% each.

These are back-to-back offline runs with warm caches. Live, with idle gaps
between callbacks and the power-saving CPU governor, the same graph took about
twice as long per period on the dev box (virtual backend, 20 s).

## Tests that need the hardware

These cannot run without the laptop and the 2i2. Run them after installing.

1. **Round-trip latency (loopback).** Patch a cable from **line out 2** to
   **input 2**, with INST off and gain low.

   ```sh
   nix shell nixpkgs#pipewire nixpkgs#jack-example-tools      # pw-jack, jack_iodelay, jack_lsp
   systemctl --user stop openamp-control openamp-engine     # free the outputs
   pw-metadata -n settings 0 clock.force-quantum 64
   pw-jack jack_iodelay &
   pw-jack jack_connect jack_delay:out "$(pw-jack jack_lsp | grep -m1 -E 'Scarlett.*playback_(FR|AUX1)')"
   pw-jack jack_connect "$(pw-jack jack_lsp | grep -m1 -E 'Scarlett.*capture_(FR|AUX1)')" jack_delay:in
   # read the "... ms total roundtrip latency" line; repeat with 32 and 128; then:
   kill %1; pw-metadata -n settings 0 clock.force-quantum 0
   systemctl --user start openamp-control
   ```

   OpenAmp adds 0 samples (verified in tests), so this number is the
   guitar-to-ear latency. The stretch goal is < 6 ms at 64, or try 32.
   `openamp-ctl status` also shows what PipeWire reports as port latency
   (`capture_latency_frames` / `playback_latency_frames`), which excludes the
   USB and converter delays.

2. **60 minutes, no xruns, 40% headroom, dual NAM.** Load the `dual-amp`
   template (or any rig with two NAM models), play or loop a DI track into
   input 1, and leave the laptop as you would at a gig (on AC power, screen on).

   ```sh
   openamp-soak --minutes 60 --max-load 60 --log ~/openamp-soak.csv
   ```

   It passes when there are 0 xruns, 0 deadline misses and 0 RT allocations,
   and no telemetry window goes over 60% load. Watch `pw-top` in parallel; its
   ERR column should stay 0. The I/O tab's DSP per block table names the
   block that was slowest when a period overran. If it fails, first try `engine.blockSize = 128`. If
   it fails at 64 but you want 64, enable `realtime.specialisation` and repeat on
   the `openamp-live` boot entry.

3. **Routing and Direct Monitor.**
   - With Direct Monitor off, a dry guitar must not be audible when OpenAmp is muted (top-bar Mute).
   - Line out 1 and line out 2 should carry the left and right sides of a stereo rig. Check with the `dual-amp` template: each output gets its own amp.
   - Headphones should mirror line outs 1/2.
4. **Hotplug.** Unplug and replug the 2i2 while OpenAmp runs. The ports should
   reconnect by themselves. If the PipeWire server goes away completely, the
   engine exits with code 3 and systemd restarts it.
5. **Touch screen and MIDI foot controller.**
   - Operate the UI with fingers only, in fullscreen.
   - Map a footswitch with MIDI Learn. It is connected automatically (`@hardware`); `pw-jack jack_lsp -t | grep -B1 midi` lists the MIDI ports.
   - Keys mode: plug in a USB keyboard, tap **Keys**, play. Check the sustain pedal on the pad, then each scene; switch a block off while holding a chord (it should ring out). Note the DSP load with the organ scene and the reverb tail. With the Salamander downloaded: make a rig from the template, play fast, loud chords with the sustain pedal down for a while (sfizz streams from the SSD; listen for dropouts) and check the DSP load.
6. **Block-size switching on hardware.** Use the I/O tab (32/64/128) or
   `pw-metadata … clock.force-quantum`. The engine must keep playing after a
   short fade.

The 10-minute virtual soak on the dev box does not stand in for test 2. It
ran dual NAM (standard A1 + real A2) + 2 IRs at 48 kHz/64 frames, with no RT
scheduling (`chrt` is refused) while sanitizer builds ran in parallel. It
recorded **FAIL**: 3,097 xruns, and a worst window of 32× the period (a 43 ms
preemption). It also recorded 0 RT allocations. Those xruns measure the dev
box's scheduler, not OpenAmp; the run shows that `openamp-soak` detects and
reports failures.

## Pi 5 / GPIO / display boundaries

The x86 laptop is the target. The project keeps these seams so a Raspberry Pi 5
port stays possible without redesign:

- **CPU architecture:**
  - The flake exposes `aarch64-linux` packages, which evaluate.
  - The A2 planar kernels (see "NAM speed") are on for every 64-bit ARM build;
    upstream measured 2.2–2.4× on a Pi 500 (Cortex-A76), bit-identical output.
  - Denormal flushing has an AArch64 (FPCR) path.
  - `engine.march` is optional; the default build is portable.
- **Audio interface:** the `Backend` interface (`engine/src/backend/backend.h`)
  separates DSP from I/O. Any ALSA device exposed by PipeWire already works
  through the JACK backend; a USB interface or audio HAT on a Pi is just
  different port regexes.
- **Physical controls (GPIO footswitches, encoders):** MIDI is the single
  control-input boundary. A GPIO adapter only needs to show up as a MIDI source:
  an ALSA sequencer or JACK MIDI port, for example a small `gpiod`→MIDI bridge,
  or `ttymidi` for a microcontroller. It is then mapped in the MIDI tab like any
  foot controller. Higher-level integrations can use the same RPC as the UI
  (`POST /api/rpc`, with `X-OpenAMP: 1`).
- **Display:** the UI is a web page with no desktop dependency. A Pi touch
  display can run it in a kiosk, for example
  `cage -- chromium --kiosk http://localhost:8484`, or the UI can be opened from
  a phone with remote access enabled.

## Independent review

A separate reviewer agent, running read-only, reviewed the whole tree. It
confirmed one bug with ASan: a heap overflow on the audio thread when a graph
for a smaller block was swapped in mid-period. All of its findings were fixed,
and each fix has a regression test:

| # | finding | severity | fix |
|---|---|---|---|
| 1 | graph swapped between sub-blocks of one host period → audio thread wrote past a smaller plan's buffers (also at first adoption) | high (confirmed with ASan) | handoff only at period boundaries, only to plans whose block divides the period |
| 2 | failed rebuild left a wrong block size → permanent silence and a rebuild loop; `rebuild` accepted any size | medium-high | size validated (16..4096, multiple of 16), applied only after success; vanished assets become warnings; a failing size is not retried in a loop |
| 3 | NaN from a node persisted in feedback state and reached the DAC (`clamp(NaN)` is NaN) | medium | per-node non-finite containment + telemetry |
| 4 | NAM loudness normalisation unbounded (+52 dB for bad metadata) | medium | limited to ±18 dB with a warning |
| 5 | rejected `set_graph` still changed live params; web retry dropped *all* assets | medium | params on reused nodes applied after success; `lenient_assets` mode reports per-node failures |
| 6 | inserting a stereo effect after a mono source fanned to L/R made it mono | medium | destinations spread over the new block's outputs |
| 7 | body size limits only via `Content-Length` (chunked bypass) | low-medium | `MaxBodySize` enforced while streaming for RPC and uploads |
| 8 | unknown peer address treated as loopback; `ImportPath` readable remotely | low | unknown peer = remote; `ImportPath` local only |
| 9 | `SameSite=Strict` cookie broke the TONE3000 OAuth return for remote clients | low | `SameSite=Lax` (writes still need `X-OpenAMP` + matching `Origin`) |
| 10 | TONE3000 bearer token sent to any `model_url` host, including `http:`; downloads not size-limited | low | token only to `*.tone3000.com` over https; https required; capped streaming download |
| 11 | `LimitRTPRIO`/`LimitMEMLOCK` in the user unit could fail with 205/LIMITS before re-login | low | removed (rtkit + PAM limits suffice) |
| 12 | IR up to 5 s could exceed the deadline at 32 frames | low | IR length capped at 2 s |

The reviewer also checked these and found them sound:
- Socket and state permissions.
- The Host, Origin and CSRF checks.
- The constant-time token comparison.
- PKCE and `state` handling.
- Path sanitising.
- Atomic writes.
- The retire queues and SPSC ownership.
- The startup mute.

## Credits

- The ambient reverb is a port of the Cloud Seed algorithm by Ghost Note Audio
  ([CloudSeedCore](https://github.com/GhostNoteAudio/CloudSeedCore), MIT).
  The copyright and permission notice is kept in
  `engine/src/nodes/ambient_node.cpp`. OpenAmp is not made or endorsed by
  Ghost Note Audio.

- The Salamander Grand Piano (not included; you download it) is by Alexander
  Holm, CC BY 3.0. sfizz is by the SFZ Tools team (BSD-2-Clause).

## Limitations

- **Hardware results are pending:** the latency, 60-minute xrun, dual-NAM-on-laptop and Scarlett routing results need the hardware. Everything else listed above ran here.
- **Headphones** on the 2i2 (3rd gen) are a hardware mirror of line outs 1/2. A separate headphone mix is not possible on this interface; it would need a 4-output interface and a third/fourth engine output (the engine supports up to 8 channels via `--outputs`).
- **TONE3000** import is implemented against their documented OAuth/PKCE API, with unit-tested PKCE and state handling. It has not run end to end, because that needs a client id registered by you; none is in the repo.
- **Direct Monitor automation** depends on the scarlett2 mixer driver's control names (kernel/firmware). The front-panel button always works.
- **Pro Audio profile switching** through the WirePlumber rule is untested on the device.
- **LV2:** plugins with their own GUIs are not shown, only their control ports as knobs. Plugins that need features OpenAmp doesn't provide (state paths, CV ports, …) are rejected with a message; the worker extension is supported. Plugin presets are control-port values only (no plugin state), so synths that keep their sound in state (Surge XT, Vitalium) can't load their patches.
- **The safety clipper can be set to `off`** in the Output block. Then nothing limits the level: digital overs clip in the converter, and the meters show it.
- **Remote access is plain HTTP** with a shared token. Use it on a trusted LAN or behind a TLS proxy.
- **Every loopback connection is trusted.** That includes other local users and a local reverse proxy. Behind a proxy on the same machine (Tailscale serve, caddy), every client looks local, so don't put one in front without its own authentication.
- **Importing from a path** (Library → path) works only from the laptop itself. Remote clients upload files instead.
- **One rig at a time:** the engine runs one rig at a time. Preset switches that change structure crossfade over about 6 ms, while scene switches are instant.

## License

MIT, see [LICENSE](LICENSE). Bundled and fetched dependencies keep their own licenses (NAM core: MIT; LV2 plugins and models: per plugin or capture).
