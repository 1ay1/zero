# zero: install the latest release for Windows (no admin, no compiler).
#
#   irm https://raw.githubusercontent.com/1ay1/zero/main/install.ps1 | iex
#
# $env:ZERO_VERSION = "v0.5.0" picks a release; $env:ZERO_BIN puts it elsewhere
# (default: %LOCALAPPDATA%\Programs\zero, added to your user PATH).
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$repo = "1ay1/zero"
$bin = if ($env:ZERO_BIN) { $env:ZERO_BIN } else { Join-Path $env:LOCALAPPDATA "Programs\zero" }
$version = if ($env:ZERO_VERSION) { $env:ZERO_VERSION } else { "latest" }

# x86_64 (ARM64 Windows runs it under emulation); no 32-bit build.
if (-not [Environment]::Is64BitOperatingSystem) { throw "zero: no prebuilt binary for 32-bit Windows; build from source: https://github.com/$repo" }
$build = [Environment]::OSVersion.Version.Build
if ($build -lt 17763) { throw "zero needs Windows 10 1809 or later (ConPTY); this is build $build" }

$asset = "zero-windows-x86_64.zip"
$url = if ($version -eq "latest") { "https://github.com/$repo/releases/latest/download/$asset" }
       else { "https://github.com/$repo/releases/download/$version/$asset" }

$tmp = Join-Path ([IO.Path]::GetTempPath()) ("zero-" + [Guid]::NewGuid())
New-Item -ItemType Directory -Path $tmp | Out-Null
try {
    Write-Host "zero: downloading $asset ($version)"
    Invoke-WebRequest -UseBasicParsing $url -OutFile "$tmp\$asset"
    Invoke-WebRequest -UseBasicParsing "$url.sha256" -OutFile "$tmp\$asset.sha256"
    $want = ((Get-Content "$tmp\$asset.sha256" -Raw) -split '\s+')[0].ToLower()
    $have = (Get-FileHash -Algorithm SHA256 "$tmp\$asset").Hash.ToLower()
    if ($want -ne $have) { throw "zero: checksum mismatch -- not installing" }
    Expand-Archive -Path "$tmp\$asset" -DestinationPath $tmp -Force

    New-Item -ItemType Directory -Force -Path $bin | Out-Null
    $dest = Join-Path $bin "zero.exe"
    # A running zero (your server) holds the file: Windows lets it be renamed
    # but not replaced. Set it aside; the next install removes it.
    Get-ChildItem $bin -Filter "zero.exe.old-*" -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
    if (Test-Path $dest) { Move-Item -Force $dest "$dest.old-$([DateTime]::Now.Ticks)" }
    Move-Item -Force "$tmp\zero.exe" $dest
    Write-Host "zero: installed $(& $dest version) -> $dest"

    # Windows Terminal: a "zero" profile (a fragment: no settings.json edit).
    # The same profile the setup.exe writes, so the two never make two.
    $frag = Join-Path $env:LOCALAPPDATA "Microsoft\Windows Terminal\Fragments\zero"
    New-Item -ItemType Directory -Force -Path $frag | Out-Null
    $json = @{ profiles = @(@{ guid = "{4c0f7a2e-9d31-4b8e-a6f2-0e5d1c7b3a90}"; name = "zero"; commandline = "`"$dest`"";
                               icon = [string][char]0x26A1; startingDirectory = "%USERPROFILE%" }) } | ConvertTo-Json -Depth 4
    [IO.File]::WriteAllText((Join-Path $frag "zero.json"), $json, (New-Object Text.UTF8Encoding $false))

    $path = [string][Environment]::GetEnvironmentVariable("Path", "User")  # ("" when the user has none: not $null)
    if (-not (($path -split ';') -contains $bin)) {
        [Environment]::SetEnvironmentVariable("Path", ($path.TrimEnd(';') + ";" + $bin).TrimStart(';'), "User")
        $env:Path += ";$bin"
        Write-Host "zero: added $bin to your PATH (new terminals pick it up)"
    }
    Write-Host "zero: run ``zero`` to start (Windows Terminal recommended)"
} finally {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
}
