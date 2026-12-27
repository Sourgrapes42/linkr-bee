# Hosting the web terminal as a service

The web terminal is a folder of static files (`web/`). The *browser* talks to
the Bee over Bluetooth or `ws://`; the server only hands out those files, so
any static file server works. Two constraints decide the setup:

| Need | Requirement |
| --- | --- |
| Web Bluetooth (BLE setup: WiFi, token) | Secure context: `http://127.0.0.1` or HTTPS |
| LAN mode to the Bee (`ws://`) | Allowed from `http://` pages; blocked from `https://` unless proxied as `wss://` |

So on a LAN host:

- **Plain HTTP** (simplest): LAN mode works everywhere; for the occasional BLE
  setup open a localhost copy, use the phone app, or tell Chrome to trust the
  origin (`chrome://flags/#unsafely-treat-insecure-origin-as-secure`).
- **HTTPS + WebSocket proxy**: both modes from every client. The terminal's
  LAN host field accepts a full URL, so enter `wss://<host>:8443/ws`; nginx
  forwards it to the Bee's plain `ws://`.

## Docker

```sh
docker compose -f deploy/web/docker-compose.yml up -d --build
# http://<host>:8765/
```

For the TLS variant, build with `nginx-tls-ws.conf.example` as the config and
mount a certificate pair (for example one minted by `step-ca` or `mkcert`,
whose root CA you then trust on the clients):

```sh
docker run -d --name linkr-bee-web --restart unless-stopped \
  -p 8443:8443 \
  -v $PWD/deploy/web/nginx-tls-ws.conf.example:/etc/nginx/conf.d/default.conf:ro \
  -v $PWD/certs:/etc/nginx/certs:ro \
  linkr-bee-web:local
```

Edit the `proxy_pass` address in that file to the Bee's IP (reserve it in
your DHCP server).

## systemd (no Docker)

```sh
useradd --system --home /opt/linkr-bee --shell /usr/sbin/nologin linkr
cp deploy/web/linkr-bee-web.service /etc/systemd/system/
systemctl enable --now linkr-bee-web
```

`serve_web.py` is the Python server from `tools/serve_web.sh` with a
`--bind` option; it serves `web/` with a large listen backlog (the default of
5 resets some of the ~30 module requests on page load and leaves the page
blank).

## Notes

- Keep the service on the LAN; the token protects the Bee, not the page.
- Tokens and host addresses live in each browser's localStorage, never on the
  server.
- A reverse proxy must forward WebSocket upgrades (`Upgrade`/`Connection`
  headers) and allow long-lived connections (`proxy_read_timeout`).

