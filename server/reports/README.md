# OpenNOW problem reports

When a launch fails, the stream ends, or a cloud session can't be stopped, the failure screen
offers **△ Send a report**. The console sends the failure to this server and shows a code
(`OPN-XXXXXX`). Once per app run, after sign-in, the console asks the server what became of the reports this console sent, and
the home screen shows a change once (for example "fixed in OpenNOW 0.4.6").

Players need no account, GitHub or other.

## What a report holds

- OpenNOW version, console firmware, GeForce NOW plan (FREE, PERFORMANCE, ULTIMATE)
- the sign-in provider (NVIDIA or the Alliance partner's name)
- what failed (`launch_failed`, `stream_ended`, `cleanup_failed`) and the message on screen
- the stream settings of that launch (engine, resolution, frame rate, codec, HDR, bitrate, audio)
- the newest part of `media.log` (48 KiB), `classic-stream.log` (160 KiB) and `network.log` (16 KiB)

The console cuts anything that looks like a credential before sending: JWTs, bearer, token and
session values, query strings, long hex or base64 runs, UUIDs. It also replaces every IP address with
`[ip]`, the player's network and NVIDIA's servers alike: IPv4, IPv6, and IPv4 written with hyphens in
a host name (`1-2-3-4.example.net`, `ip-1-2-3-4.region.compute.internal`); ports stay. A four-part
version such as `131.0.0.0` looks the same as an IPv4 address and is replaced too; three-part versions,
dates and times are not. The server applies the same kind of filter again before it stores a report, so
reports from older consoles are covered. It does not store the sender's address, and nginx keeps no access
log for these hosts. Reports are deleted after 30 days.

Only the console that sent a report can read its status back: it keeps a random 256-bit secret
in `reports.bin`, and the server stores only that secret's SHA-256.

## API (public, `https://reports.testvps.xyz`)

| Request | Answer |
| --- | --- |
| `POST /v1/reports` JSON body (≤ 600 KiB), see `parse_report` in `app.py` | `201 {"code": "OPN-XXXXXX"}` |
| `GET /v1/reports/<code>` with `Authorization: Bearer <secret>` | `200 {"status", "fixed_in", "reply", "updated", "revision"}` (revision goes up on every admin save), else `404` |

nginx limits each address to 6 reports a minute and 30 status reads a minute.

## Admin (`https://reports-admin.testvps.xyz`)

Only reachable on the tailnet, behind the testvps SSO (Pocket ID, group `media-admins`). It lists
reports with filters (status, version, firmware, kind, engine), shows one report with its logs, and
sets its status (`open`, `needinfo`, `fixed`, `wontfix`), the version that fixes it, and one line
the console shows to the player.

The admin listener (port 8711) is a separate socket from the public one (8710): the public
vhost cannot reach it.

## Deployment (dedie)

```
/opt/opennow-reports/        Dockerfile, app.py, compose.yaml
/opt/opennow-reports/data/   reports.sqlite3 (uid 10001, mode 700)
```

The container runs as an unprivileged user with a read-only root, no capabilities, 256 MB of
memory and 64 processes. It has no Docker socket and no path on the host except `data/`. Both
ports are bound to 127.0.0.1.

```bash
# update the service
tar cf - --no-xattrs Dockerfile app.py compose.yaml | ssh dedie 'sudo tar xf - -C /opt/opennow-reports && cd /opt/opennow-reports && sudo docker compose up -d --build'
```

nginx: `deploy/opennow-reports-zones.conf` goes in `/etc/nginx/conf.d/`, and the two vhosts in
`sites-available` with links in `sites-enabled`. `reports.testvps.xyz` (public, A record
54.38.44.140) has an HTTP-01 certificate from certbot. `reports-admin.testvps.xyz` (A record
100.79.32.84, the tailnet address) has a DNS-01 certificate through the Cloudflare plugin, and
is listed in `whitelist_domains` of `/etc/testvps-sso/oauth2-proxy.cfg`.

## Tests

```bash
python3 -I server/reports/test_app.py
```
