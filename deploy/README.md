# zero.xibe.ai: deploys itself

You never run a deploy. Edit `docs/*.md` or `site/`, push to `main`, and
https://zero.xibe.ai is updated within seconds. A new release (the version in
the nav comes from the latest git tag) updates it too.

```
push to main / release published  ──▶  GitHub  ──webhook (HMAC)──▶  https://xibe.ai/_deploy-hook
                                                                         │ nginx → 127.0.0.1:9099
                                                                         ▼
                                       webhook.mjs (xibe-deploy-hook.service, in the agentty site repo)
                                                                         │ 3 s debounce
                                                                         ▼
                                       deploy/autodeploy.sh ──flock──▶ deploy/deploy.sh
                                           fetch + reset to origin/main      tools/site.py → rsync → /var/www/zero.xibe.ai

  + zero-site-deploy.timer ── every 30 min ──▶ autodeploy.sh   (backstop; skips when nothing changed)
```

| File | Role |
|------|------|
| `autodeploy.sh` | fetches `origin/main` and tags into its own checkout (`~/.cache/zero-site/repo`), skips when nothing moved, runs `deploy.sh` (retries once) |
| `deploy.sh` | `tools/site.py --base / --url https://zero.xibe.ai` → rsync to `/var/www/zero.xibe.ai`; installs the vhost and reloads nginx only if it changed |
| `zero.xibe.ai.nginx` | the vhost (wildcard `*.xibe.ai` cert, hashed assets cached a year, HTML revalidated) |
| `zero-site-deploy.service` / `.timer` | the 30-minute backstop |
| `zero-site-deploy.sudoers` | the exact privileged commands `deploy.sh` runs, no password |

The checkout is reset to `origin/main` on every run: never edit in it.

## The old address

`1ay1.github.io/zero` still works: `.github/workflows/site.yml` publishes a stub
for every page that forwards to the same page on zero.xibe.ai
(`tools/site.py --redirect`).

## Setting it up on a box

```sh
sudo install -m 0440 deploy/zero-site-deploy.sudoers /etc/sudoers.d/zero-site-deploy
sudo visudo -cf /etc/sudoers.d/zero-site-deploy
sudo cp deploy/zero-site-deploy.service deploy/zero-site-deploy.timer /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now zero-site-deploy.timer
bash deploy/autodeploy.sh        # first deploy (clones, builds, installs the vhost)
```

DNS: `zero.xibe.ai` is covered by the `*.xibe.ai` record in Cloudflare. The GitHub
webhook (repo → Settings → Webhooks): payload `https://xibe.ai/_deploy-hook`,
`application/json`, the secret from `/etc/xibe-deploy.env`, events *Pushes* and
*Releases*. `webhook.mjs` routes `1ay1/zero` to this deploy.

## Watching it

```sh
systemctl list-timers zero-site-deploy.timer
tail -f ~/.cache/zero-site/autodeploy.log
journalctl -u xibe-deploy-hook.service -f
```
