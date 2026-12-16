{ rev ? null }: (final: prev: {
  dux-qt-runtime = final.callPackage ./default.nix {
    gitRev = rev;
  };
  dux-qt-base = final.dux-qt-runtime;
})
