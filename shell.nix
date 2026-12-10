## `nix-shell` at the repo root gives everything the CMake build needs (BUILDING.md):
##   tools/fetch_deps.sh
##   cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTRUCKKIT_BUILD_VST3=OFF
##   cmake --build build            -> build/StruckKit.clap
## On NixOS STRUCKKIT_NIX_RPATH turns on by itself, so the .clap finds libGL/libX11 in /nix/store.
{ pkgs ? import (builtins.fetchTarball {
    url = "https://releases.nixos.org/nixos/24.05/nixos-24.05.7376.b134951a4c9f/nixexprs.tar.xz";
    sha256 = "1f8j7fh0nl4qmqlxn6lis8zf7dnckm6jri4rwmj0qm1qivhr58lv";
  }) {} }:
pkgs.mkShell {
  nativeBuildInputs = [ pkgs.cmake pkgs.ninja pkgs.pkg-config pkgs.python3 pkgs.git ];
  buildInputs = [
    pkgs.libGL pkgs.xorg.libX11 pkgs.xorg.libXext pkgs.xorg.libXrandr pkgs.xorg.libXcursor
  ];
}
