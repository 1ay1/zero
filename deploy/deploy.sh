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

echo "==> publish to $WEBROOT"
sudo -n /usr/bin/mkdir -p "$WEBROOT"
sudo -n /usr/bin/rsync -a --delete "$OUT/" "$WEBROOT/"
sudo -n /usr/bin/chown -R http:http "$WEBROOT"

# The vhost lives in git too; reload nginx only when it actually changed.
if ! sudo -n /usr/bin/cmp -s "$NGINX_SRC" "$NGINX_DST" 2>/dev/null; then
  echo "==> nginx vhost changed: installing"
  sudo -n /usr/bin/cp "$NGINX_SRC" "$NGINX_DST"
  sudo -n /usr/bin/ln -sf "$NGINX_DST" /etc/nginx/sites-enabled/zero.xibe.ai
  sudo -n /usr/bin/nginx -t
  sudo -n /usr/bin/systemctl reload nginx
fi
echo "==> live: https://zero.xibe.ai"
