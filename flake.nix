{
  # zero on Nix / NixOS: the release's static binary.
  #
  #   nix run github:1ay1/zero
  #   nix profile install github:1ay1/zero
  #
  # CI keeps the version and hashes here current after every release (publish.yml).
  description = "zero: terminal tabs that survive, with your terminal's own scrollback";
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      version = "0.8.3";
      bins = {
        x86_64-linux = { arch = "x86_64"; sha256 = "3ff89225530821f755564f95c9fb0e4ebad667d35efeb14a5db285009ed5a2f6"; };
        aarch64-linux = { arch = "aarch64"; sha256 = "456985998c61a032976ed5db3f9eaf8f480039dd8224cd5b685588f7ab16c611"; };
      };
      pkg = system:
        let pkgs = nixpkgs.legacyPackages.${system}; b = bins.${system}; in
        pkgs.stdenvNoCC.mkDerivation {
          pname = "zero-term";
          inherit version;
          src = pkgs.fetchurl {
            url = "https://github.com/1ay1/zero/releases/download/v${version}/zero-linux-${b.arch}";
            sha256 = b.sha256;
          };
          dontUnpack = true;
          installPhase = "install -Dm755 $src $out/bin/zero";
          meta = {
            description = "Terminal tabs that survive, with your terminal's own scrollback";
            homepage = "https://zero.xibe.ai/";
            license = pkgs.lib.licenses.mit;
            mainProgram = "zero";
            platforms = builtins.attrNames bins;
          };
        };
    in {
      packages = nixpkgs.lib.genAttrs (builtins.attrNames bins) (system: { default = pkg system; zero = pkg system; });
    };
}
