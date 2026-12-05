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
  nam-core,
}:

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
    "-DOPENAMP_NAM_SOURCE_DIR=${nam-core}"
    # Portable baseline: no -march=native in a reproducible build. x86-64-v3 (AVX2/FMA) is
    # supported by the Ryzen 7940HS; opt in through the NixOS module if desired.
    "-DOPENAMP_MARCH="
  ];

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
