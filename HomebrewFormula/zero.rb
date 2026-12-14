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
  version "0.7.4"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-aarch64"
      sha256 "c9e4c08e7dabd091e6d45783c26ae92e95f7f4fa98212692d9f6fcc38ecdee4f"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-x86_64"
      sha256 "92dcc19c01464c2b06cef0366214ba916f26a98c1663d951c9814bc13078740b"
    end
  end
  on_linux do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-aarch64"
      sha256 "6948ced55213033be9a6e79314d4189ad192b22c5aee12cde8034d2ec096a226"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-x86_64"
      sha256 "6b19c4249502acde4b053ceb869bd23125759a69bed36e9c84b1f1dbd6fddc69"
    end
  end

  def install
    bin.install Dir["zero-*"].first => "zero"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/zero version")
  end
end
