{
  lib,
  runCommand,
  jack2,
  jack-example-tools,
  curl,
  python3,
  coreutils,
  gnugrep,
  mda_lv2,
  setbfree,
  sfizz-ui,
  openamp,
}:

# tests/integration.sh inside the build sandbox: jackd (dummy driver) + the
# packaged engine + the packaged control service. No audio hardware needed.
runCommand "openamp-integration-test"
  {
    nativeBuildInputs = [
      jack2
      jack-example-tools
      curl
      python3
      coreutils
      gnugrep
    ];
    src = lib.fileset.toSource {
      root = ../tests;
      fileset = ../tests/integration.sh;
    };
  }
  ''
    export HOME=$TMPDIR
    export LV2_PATH=${mda_lv2}/lib/lv2:${setbfree}/lib/lv2:${sfizz-ui}/lib/lv2 KEYS_REQUIRED=1
    ENGINE_BIN=${openamp}/bin \
    CONTROL=${openamp}/bin/openamp-control \
    GRAPHS=${openamp}/share/openamp/graphs \
      bash $src/integration.sh 2>&1 | tee $TMPDIR/log
    grep -q '^PASS' $TMPDIR/log
    cp $TMPDIR/log $out
  ''
