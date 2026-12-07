{
  description = "OpenAmp: live guitar signal-processing host (NAM + IR + stereo FX) with a touch UI";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

    # Upstream NeuralAmpModelerCore, pinned to an exact commit (v0.6.0 + linear prewarm fix).
    # Submodules (Eigen, AudioDSPTools) are fetched at the revisions upstream pins.
    nam-core = {
      url = "git+https://github.com/sdatkinson/NeuralAmpModelerCore?rev=d3189ed482ded880c128bf312941266c4fa5ceec&submodules=1";
      flake = false;
    };
  };

  outputs =
    { self, nixpkgs, nam-core }:
    let
      lib = nixpkgs.lib;
      # x86_64 is the primary target (ThinkPad Z16); aarch64 kept buildable for a later Pi 5 port.
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAllSystems = f: lib.genAttrs systems (system: f system nixpkgs.legacyPackages.${system});
    in
    {
      overlays.default = final: prev: {
        openamp-engine = final.callPackage ./nix/engine.nix { inherit nam-core; };
        openamp-web = final.callPackage ./nix/web.nix { };
        openamp = final.callPackage ./nix/openamp.nix { };
      };

      packages = forAllSystems (
        system: pkgs:
        let
          engine = pkgs.callPackage ./nix/engine.nix { inherit nam-core; };
          web = pkgs.callPackage ./nix/web.nix { };
          openamp = pkgs.callPackage ./nix/openamp.nix {
            openamp-engine = engine;
            openamp-web = web;
          };
        in
        {
          openamp-engine = engine;
          openamp-web = web;
          inherit openamp;
          default = openamp;
        }
      );

      apps = forAllSystems (
        system: pkgs:
        let
          pk = self.packages.${system};
          mk = drv: name: {
            type = "app";
            program = "${drv}/bin/${name}";
            meta.description = "OpenAmp ${name}";
          };
        in
        {
          default = mk pk.openamp "openamp";
          openamp = mk pk.openamp "openamp";
          engine = mk pk.openamp-engine "openamp-engine";
          render = mk pk.openamp-engine "openamp-render";
          bench = mk pk.openamp-engine "openamp-bench";
          ctl = mk pk.openamp-engine "openamp-ctl";
          soak = mk pk.openamp "openamp-soak";
          control = mk pk.openamp-web "openamp-control";
        }
      );

      nixosModules.default = import ./nix/module.nix { inherit self; };
      nixosModules.openamp = self.nixosModules.default;

      checks = forAllSystems (
        system: pkgs:
        {
          engine = self.packages.${system}.openamp-engine; # runs ctest in checkPhase
          web = self.packages.${system}.openamp-web; # runs typecheck + vitest in checkPhase
          integration = pkgs.callPackage ./nix/integration-test.nix {
            openamp = self.packages.${system}.openamp;
          };
        }
        // lib.optionalAttrs (system == "x86_64-linux") {
          nixos-module = pkgs.callPackage ./nix/vm-test.nix { inherit self; };
        }
      );

      devShells = forAllSystems (
        system: pkgs: {
          default = pkgs.mkShell {
            name = "openamp-dev";
            inputsFrom = [ self.packages.${system}.openamp-engine ];
            packages = with pkgs; [
              cmake
              ninja
              pkg-config
              gdb
              nodejs_24
              jack2 # jackd -d dummy for hardware-free JACK tests
              jack-example-tools # jack_lsp, jack_connect, jack_iodelay
              pipewire # pw-jack, pw-top, pw-metadata
              alsa-utils # aplay -l, amixer
              lilv # lv2ls, lv2info
              swh_lv2 # small LV2 plugin set used by tests
              mda_lv2 # instruments (piano, electric piano, JX10 synth) used by tests and the keys rig
              setbfree # tonewheel organ (needs the LV2 worker)
              sfizz-ui # SFZ sampler (sampled pianos such as Salamander)
              python3
              sox
              socat
              jq
            ];
            OPENAMP_NAM_SRC = "${self.packages.${system}.openamp-engine.namSource}";
            LV2_PATH = "${pkgs.swh_lv2}/lib/lv2:${pkgs.mda_lv2}/lib/lv2:${pkgs.setbfree}/lib/lv2:${pkgs.sfizz-ui}/lib/lv2";
            shellHook = ''
              echo "openamp dev shell: NAM core at $OPENAMP_NAM_SRC"
            '';
          };
        }
      );

      formatter = forAllSystems (system: pkgs: pkgs.nixfmt);
    };
}
