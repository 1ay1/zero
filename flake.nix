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
      version = "0.7.3";
      bins = {
        x86_64-linux = { arch = "x86_64"; sha256 = "552dc03faac921ad54f31ed447e791eb1df599394d6831ce565a5ee55c387189"; };
        aarch64-linux = { arch = "aarch64"; sha256 = "7ca69e14a760cd5cfba233f190b8d3da617506e812d75828aa7c5e5d5f7343fe"; };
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
            homepage = "https://1ay1.github.io/zero/";
            license = pkgs.lib.licenses.mit;
            mainProgram = "zero";
            platforms = builtins.attrNames bins;
          };
        };
    in {
      packages = nixpkgs.lib.genAttrs (builtins.attrNames bins) (system: { default = pkg system; zero = pkg system; });
    };
}
