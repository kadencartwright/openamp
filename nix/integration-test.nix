{
  lib,
  runCommand,
  jack2,
  jack-example-tools,
  curl,
  python3,
  coreutils,
  gnugrep,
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
    ENGINE_BIN=${openamp}/bin \
    CONTROL=${openamp}/bin/openamp-control \
    GRAPHS=${openamp}/share/openamp/graphs \
      bash $src/integration.sh 2>&1 | tee $TMPDIR/log
    grep -q '^PASS' $TMPDIR/log
    cp $TMPDIR/log $out
  ''
