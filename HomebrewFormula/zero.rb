# zero for Homebrew, from the release's prebuilt binaries (macOS on Apple
# Silicon and Intel, Linux on x86_64 and aarch64). This repo is its own tap:
#
#   brew tap 1ay1/zero https://github.com/1ay1/zero
#   brew install 1ay1/zero/zero
#
# CI keeps the version and hashes current after every release (publish.yml).
class Zero < Formula
  desc "Terminal tabs that survive, with your terminal's own scrollback"
  homepage "https://zero.xibe.ai/"
  version "0.8.2"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-aarch64"
      sha256 "12751c5cc47c47ec3ff6ee23a34b34282387efd1ca7a6b57bea4283672adec0d"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-x86_64"
      sha256 "008d49c1417839397548007f77f25ab344bc5ee713495e70b6aa9df0c50ed5e4"
    end
  end
  on_linux do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-aarch64"
      sha256 "c5157d55ccacd235e9ee67f871941cb083279f5cb7bc7f9e8205e391c2ac98fa"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-x86_64"
      sha256 "162f18799a66902a31e9844b58847dc0900643e30cb738e37a7a1d8183d0fc08"
    end
  end

  def install
    bin.install Dir["zero-*"].first => "zero"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/zero version")
  end
end
