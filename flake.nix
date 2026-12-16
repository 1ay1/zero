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
      version = "0.7.6";
      bins = {
        x86_64-linux = { arch = "x86_64"; sha256 = "0f5a7369ff682360d641d316596037658e3bd3e150c348846c611192129869bd"; };
        aarch64-linux = { arch = "aarch64"; sha256 = "121d8fd4cdb9ba7cc02784490c0a5542e653e0336c091a39855daeb6835857fe"; };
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
