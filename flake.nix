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
      version = "0.5.1";
      bins = {
        x86_64-linux = { arch = "x86_64"; sha256 = "c555a6389869c6cc4123e855cabf7843d6cbba6c4b649c0a2d61bc787a6fd020"; };
        aarch64-linux = { arch = "aarch64"; sha256 = "77dba3a415d24ceebdb4c5b50093d6cda6d146222921e6e457f974461e45ed76"; };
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
