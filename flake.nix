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
      version = "0.7.0";
      bins = {
        x86_64-linux = { arch = "x86_64"; sha256 = "b273d5fad52779b4b982371ce81b1f26f4fa38f09a79c2712576a7fec72b5f63"; };
        aarch64-linux = { arch = "aarch64"; sha256 = "d021e0a8602f5a3a70e5ce9bdbaf1c15a40258b9117ac13d2aa210087f8d1084"; };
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
