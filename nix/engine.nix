{
  lib,
  stdenv,
  cmake,
  ninja,
  pkg-config,
  libjack2,
  lilv,
  lv2,
  libsndfile,
  pffft,
  doctest,
  swh_lv2,
  mda_lv2,
  setbfree,
  sfizz-ui,
  runCommand,
  nam-core,
}:

let
  # NeuralAmpModelerCore with the A2 "planar" kernels added (patches/nam-a2-planar.patch):
  # about 3x faster A2 models where they are active (x86_64 built with AVX2+FMA, i.e.
  # engine.march = "x86-64-v3" or higher; every 64-bit ARM). Elsewhere they compile to
  # nothing and NAM is unchanged. Only NAM/ is copied and patched; the bundled
  # dependencies (Eigen etc., ~4000 files) are linked, not copied.
  namSource = runCommand "nam-core-a2-planar" { } ''
    mkdir $out
    for f in ${nam-core}/*; do
      case "$(basename "$f")" in
        NAM) cp -r "$f" $out/NAM ;;
        *) ln -s "$f" "$out/$(basename "$f")" ;;
      esac
    done
    chmod -R u+w $out/NAM
    cd $out
    patch -p1 --no-backup-if-mismatch < ${./patches/nam-a2-planar.patch}
  '';
in
stdenv.mkDerivation {
  pname = "openamp-engine";
  version = "0.1.0";

  src = lib.fileset.toSource {
    root = ../engine;
    fileset = ../engine;
  };

  nativeBuildInputs = [
    cmake
    ninja
    pkg-config
  ];

  buildInputs = [
    libjack2 # JACK client API; at runtime pw-jack / PipeWire's libjack is used on NixOS
    lilv
    lv2
    libsndfile
    pffft
  ];

  checkInputs = [ doctest ];
  nativeCheckInputs = [
    swh_lv2
    mda_lv2
    setbfree
    sfizz-ui
  ];

  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DOPENAMP_NAM_SOURCE_DIR=${namSource}"
    # Portable baseline: no -march=native in a reproducible build. x86-64-v3 (AVX2/FMA) is
    # supported by the Ryzen 7940HS; opt in through the NixOS module if desired.
    "-DOPENAMP_MARCH="
  ];

  passthru = { inherit namSource; };

  doCheck = true;
  # Tests use example .nam files shipped in the pinned NeuralAmpModelerCore sources
  # and the swh LV2 bundle for the plugin-host test.
  preCheck = ''
    export LV2_PATH=${swh_lv2}/lib/lv2:${mda_lv2}/lib/lv2:${setbfree}/lib/lv2:${sfizz-ui}/lib/lv2
  '';
  checkPhase = ''
    runHook preCheck
    ctest --output-on-failure -j $NIX_BUILD_CORES
    runHook postCheck
  '';

  meta = {
    description = "OpenAmp real-time engine: NAM, IR convolution, stereo FX, LV2 hosting, JACK backend";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
    mainProgram = "openamp-engine";
  };
}
