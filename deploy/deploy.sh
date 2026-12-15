#!/usr/bin/env bash
# Build the zero website and publish it to zero.xibe.ai. Safe to re-run.
# Normally run by autodeploy.sh, which pulls first.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${OUT:-$HOME/.cache/zero-site/out}"
WEBROOT="/var/www/zero.xibe.ai"
NGINX_SRC="$ROOT/deploy/zero.xibe.ai.nginx"
NGINX_DST="/etc/nginx/sites-available/zero.xibe.ai"

echo "==> build ($(git -C "$ROOT" describe --tags --always))"
rm -rf "$OUT"
python3 "$ROOT/tools/site.py" --out "$OUT" --base / --url https://zero.xibe.ai

OLD_MAP="$(cat "$WEBROOT/sitemap.xml" 2>/dev/null || true)"

echo "==> publish to $WEBROOT"
sudo -n /usr/bin/mkdir -p "$WEBROOT"
sudo -n /usr/bin/rsync -a --delete "$OUT/" "$WEBROOT/"
sudo -n /usr/bin/chown -R http:http "$WEBROOT"

# Tell search engines that use IndexNow (Bing, Yandex, Seznam, Naver) which
# pages are new or changed, once per real change: only when the sitemap (its
# URLs and real lastmod dates) differs from the one that was live. Best effort.
KEYFILE="$(cd "$OUT" && ls [0-9a-f]*.txt 2>/dev/null | grep -E '^[0-9a-f]{32}\.txt$' | head -1 || true)"
if [ -n "$KEYFILE" ] && [ "$OLD_MAP" != "$(cat "$OUT/sitemap.xml")" ]; then
  python3 - "$OUT/sitemap.xml" "${KEYFILE%.txt}" <<'PY' || echo "   (IndexNow ping skipped)"
import json, re, sys, urllib.request
urls = re.findall(r"<loc>([^<]+)</loc>", open(sys.argv[1]).read())
body = json.dumps({"host": "zero.xibe.ai", "key": sys.argv[2], "keyLocation": f"https://zero.xibe.ai/{sys.argv[2]}.txt", "urlList": urls}).encode()
req = urllib.request.Request("https://api.indexnow.org/indexnow", body, {"Content-Type": "application/json; charset=utf-8"})
print("   IndexNow:", urllib.request.urlopen(req, timeout=15).status, f"({len(urls)} urls)")
PY
fi

# The vhost lives in git too; reload nginx only when it actually changed.
if ! sudo -n /usr/bin/cmp -s "$NGINX_SRC" "$NGINX_DST" 2>/dev/null; then
  echo "==> nginx vhost changed: installing"
  sudo -n /usr/bin/cp "$NGINX_SRC" "$NGINX_DST"
  sudo -n /usr/bin/ln -sf "$NGINX_DST" /etc/nginx/sites-enabled/zero.xibe.ai
  sudo -n /usr/bin/nginx -t
  sudo -n /usr/bin/systemctl reload nginx
fi
echo "==> live: https://zero.xibe.ai"
