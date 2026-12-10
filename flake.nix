{
  # nix build github:GitHuhl/StruckKit          -- result/lib/clap/StruckKit.clap
  # nix build github:GitHuhl/StruckKit#clap     -- the same
  # Copy or link result/lib/clap/StruckKit.clap into ~/.clap/.
  description = "StruckKit: a modal / physically modelled drum kit (CLAP)";

  # The exact nixpkgs tarball shell.nix pins (the same one GatorBass and HDS use).
  inputs.nixpkgs = {
    url = "https://releases.nixos.org/nixos/24.05/nixos-24.05.7376.b134951a4c9f/nixexprs.tar.xz";
    flake = false;
  };

  # The git submodules, pinned to the commits this tree records (`git ls-tree HEAD dpf external/`).
  # A flake's own source never includes submodule contents, so they come in as inputs and are
  # copied into place before CMake runs. Bump a rev here whenever the submodule moves.
  inputs.dpf = {
    url = "git+https://github.com/erickampman/DPF?rev=1322d896c48e69e5af83224f6b6820a9d3e7d391&submodules=1";
    flake = false;
  };
  inputs.clap = {
    url = "git+https://github.com/free-audio/clap?rev=cd94482ba5941ae410809b6fbaed3bc851044270";
    flake = false;
  };
  inputs.uw-core = {
    url = "git+https://github.com/erickampman/uw-core?rev=1acd39bf6bb1f14f165e9ef38500c64a392d6a47";
    flake = false;
  };

  outputs = { self, nixpkgs, dpf, clap, uw-core }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      lib = import "${nixpkgs}/lib";
      forAll = f: lib.genAttrs systems (system: f (import nixpkgs { inherit system; }));
      build = pkgs: pkgs.stdenv.mkDerivation {
        pname = "struckkit-clap";
        version = self.shortRev or self.dirtyShortRev or "dev";
        src = self;
        nativeBuildInputs = [ pkgs.cmake pkgs.ninja pkgs.pkg-config pkgs.python3 ];
        buildInputs = [
          pkgs.libGL pkgs.xorg.libX11 pkgs.xorg.libXext pkgs.xorg.libXrandr pkgs.xorg.libXcursor
        ];
        postUnpack = ''
          for d in dpf external/clap external/uw-core; do rm -rf "$sourceRoot/$d"; done
          mkdir -p $sourceRoot/external
          cp -r ${dpf} $sourceRoot/dpf
          cp -r ${clap} $sourceRoot/external/clap
          cp -r ${uw-core} $sourceRoot/external/uw-core
          chmod -R u+w $sourceRoot/dpf $sourceRoot/external
        '';
        cmakeFlags = [
          "-DSTRUCKKIT_BUILD_VST3=OFF"
          "-DSTRUCKKIT_NIX_RPATH=ON"
          # uw-core's own nested clap submodule: point it at the pinned one above instead.
          "-DUW_CORE_CLAP_INCLUDE_DIR=${clap}/include"
        ];
        enableParallelBuilding = true;
        doCheck = true;
        checkPhase = "ctest --output-on-failure";
        installPhase = "install -Dm755 StruckKit.clap $out/lib/clap/StruckKit.clap";
        meta = { platforms = systems; };
      };
    in {
      packages = forAll (pkgs: rec {
        clap = build pkgs;
        default = clap;
      });
      devShells = forAll (pkgs: { default = import ./shell.nix { inherit pkgs; }; });
    };
}
