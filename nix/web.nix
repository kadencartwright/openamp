{
  lib,
  buildNpmPackage,
  importNpmLock,
  nodejs_24,
  makeWrapper,
}:

# The Effect control service (runs from TypeScript sources on Node 24's
# built-in type stripping; no transpile step) plus the built effect/ui bundle.
buildNpmPackage {
  pname = "openamp-web";
  version = "0.1.0";

  src = lib.fileset.toSource {
    root = ../web;
    fileset = lib.fileset.unions [
      ../web/package.json
      ../web/package-lock.json
      ../web/tsconfig.json
      ../web/vite.config.ts
      ../web/vitest.config.ts
      ../web/index.html
      ../web/public
      ../web/src
      ../web/test
    ];
  };

  nodejs = nodejs_24;
  # Dependencies come straight from package-lock.json (no vendor hash to bump).
  npmDeps = importNpmLock { npmRoot = ../web; };
  npmConfigHook = importNpmLock.npmConfigHook;

  nativeBuildInputs = [ makeWrapper ];

  npmBuildScript = "build";

  doCheck = true;
  checkPhase = ''
    runHook preCheck
    npm run typecheck
    npm test
    runHook postCheck
  '';

  installPhase = ''
    runHook preInstall
    npm prune --omit=dev --no-audit --no-fund
    # build/test tooling that prune leaves behind (native compilers, bundler)
    rm -rf node_modules/{@vitest,@typescript,@rolldown,@oxc-project,@types,@redis,redis,typescript,vite,vitest,happy-dom}
    app=$out/lib/openamp-web
    mkdir -p $app $out/bin
    cp -r package.json src dist node_modules $app/
    makeWrapper ${lib.getExe nodejs_24} $out/bin/openamp-control \
      --add-flags $app/src/server/main.ts \
      --set-default OPENAMP_UI_DIR $app/dist
    runHook postInstall
  '';

  meta = {
    description = "OpenAmp control service (Effect) and touch UI (effect/ui)";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
    mainProgram = "openamp-control";
  };
}
