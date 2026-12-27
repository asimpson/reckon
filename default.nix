{ pkgs ? import <nixpkgs> { } }:

let
  inherit (pkgs) lib stdenv;
in
stdenv.mkDerivation {
  pname = "reckon";
  version = builtins.head (builtins.match ".*ShortVersionString</key><string>([^<]*)<.*" (builtins.readFile ./Info.plist));
  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [ ./Makefile ./core.cpp ./core.h ./linux.cpp ./macos.mm ./Info.plist ./icon.svg ./dev.asimpson.reckon.desktop ];
  };

  nativeBuildInputs = [ pkgs.pkg-config ]
    ++ lib.optional stdenv.isLinux pkgs.wrapGAppsHook4
    ++ lib.optionals stdenv.isDarwin [ pkgs.librsvg pkgs.libicns ];
  buildInputs = [ pkgs.libqalculate ] ++ lib.optional stdenv.isLinux pkgs.gtk4;

  makeFlags = [ "PREFIX=$(out)" ];
  enableParallelBuilding = true;

  meta = {
    description = "A notepad that does math";
    license = lib.licenses.gpl2Plus;
    mainProgram = "reckon";
    platforms = lib.platforms.linux ++ lib.platforms.darwin;
  };
}
