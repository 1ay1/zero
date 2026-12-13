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
  version "0.7.2"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-aarch64"
      sha256 "a389096037cc2e36d3df985db017b34ad4c2c7de6748bf226384431dba3ab27f"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-macos-x86_64"
      sha256 "b244910554ae2abfbbeac63e27f79e89c54efb208f6a496d50f897d86ede0d93"
    end
  end
  on_linux do
    on_arm do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-aarch64"
      sha256 "467c8ebb074969538eef03a24615d23868a3f4b030c2766d4be788d4a84938b3"
    end
    on_intel do
      url "https://github.com/1ay1/zero/releases/download/v#{version}/zero-linux-x86_64"
      sha256 "fe3f194c5dbd1afc03118d42c5ff1349cad2aae6eefd3d1380201efd68f76684"
    end
  end

  def install
    bin.install Dir["zero-*"].first => "zero"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/zero version")
  end
end
