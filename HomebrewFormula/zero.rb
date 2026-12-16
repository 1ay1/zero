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
  version "0.7.6"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-aarch64"
      sha256 "e322eba569b8e8dd8b22735b447e234357f159198e9af86ee6bb8775da048853"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-x86_64"
      sha256 "d84a21dfce093ccd7267ebeb0078074341b9dcfe0042fb19ac3757763f2e8291"
    end
  end
  on_linux do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-aarch64"
      sha256 "121d8fd4cdb9ba7cc02784490c0a5542e653e0336c091a39855daeb6835857fe"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-x86_64"
      sha256 "0f5a7369ff682360d641d316596037658e3bd3e150c348846c611192129869bd"
    end
  end

  def install
    bin.install Dir["zero-*"].first => "zero"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/zero version")
  end
end
