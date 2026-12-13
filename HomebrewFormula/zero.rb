# zero for Homebrew, from the release's prebuilt binaries (macOS on Apple
# Silicon and Intel, Linux on x86_64 and aarch64). This repo is its own tap:
#
#   brew tap 1ay1/zero https://github.com/1ay1/zero
#   brew install 1ay1/zero/zero
#
# CI keeps the version and hashes current after every release (publish.yml).
class Zero < Formula
  desc "Terminal tabs that survive, with your terminal's own scrollback"
  homepage "https://1ay1.github.io/zero/"
  version "0.7.0"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-aarch64"
      sha256 "58b3ffe93382b1b8f6e8f76391ba78d29a64c84a1ce4d602da60ad90299cd1d5"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-x86_64"
      sha256 "519e674c9128e893932f0e067d7536ca0177e5b5ca596c5b89975d1136168229"
    end
  end
  on_linux do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-aarch64"
      sha256 "d021e0a8602f5a3a70e5ce9bdbaf1c15a40258b9117ac13d2aa210087f8d1084"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-x86_64"
      sha256 "b273d5fad52779b4b982371ce81b1f26f4fa38f09a79c2712576a7fec72b5f63"
    end
  end

  def install
    bin.install Dir["zero-*"].first => "zero"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/zero version")
  end
end
