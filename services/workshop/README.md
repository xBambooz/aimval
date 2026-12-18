# AimVal Workshop service

This service manages AimVal publishing, likes and leaderboards with Discord sign in.
It uses its own catalog and does not contact the upstream openVaim service.

## Browse and import

Open `/browse` on the local service or `/aimval/workshop/browse` behind the supplied
nginx configuration. This read-only HTML view needs no client scripts, account or
external resources. Search approved drills by name, author or code and filter by map.
Open a drill, choose **Download JSON**, then select **Creator → Import drill** in AimVal.
Older uploads that lack required fields are marked **Preview only**.

## Contract

All `/v1` responses are JSON under `https://bambooz.dev/aimval/workshop/`.

- `GET /v1/health` public status, never includes secrets.
- `GET /v1/auth/discord/url?state=&challenge=` public PKCE authorize URL for the desktop client.
- `POST /v1/auth/discord/exchange` `{code, verifier}` returns an opaque session token.
- `GET /v1/auth/session` with `Authorization: Bearer <token>` returns `{user: {id, name}}` for an active session. Missing, expired or logged out sessions return 401; banned accounts return 403.
- `POST /v1/auth/logout` with `Authorization: Bearer <token>`.
- `GET /v1/workshop?page=1` lists approved drills, 50 per page. Optional `q` matches
  a literal substring of the title, creator name or share code (up to 128 characters,
  ASCII case-insensitive). Use `map` for an exact map ID and `sort=popular` for most
  likes first. The default is `sort=newest`. Filters apply before pagination and
  `total` counts all matches. Public and moderation pages start at 1. An invalid
  page number returns 400 and a valid page beyond the last result returns an empty list.
- `GET /v1/scenes/<16 hex>` `{item, scene}` for an approved drill.
- `GET /v1/scenes/<16 hex>?format=drill` downloads an approved drill as
  `set-<code>.json` for Creator's Import command. It uses numeric status and
  includes the native drill metadata. Incomplete legacy documents return 422.
  The desktop parser still validates the full scene on import. The ordinary
  scene endpoint retains its string status and original response shape.
- `POST /v1/workshop` publishes `{title, description, mapId, doc}`. The service assigns
  the share code. Both `mapId` and `doc.environment.map` must identify the same map
  by string ID, or both be absent or null for a mapless drill.
  New drills are `pending` until a moderator approves them. Each account
  can make ten uploads in a rolling 24-hour window.
- `GET /v1/workshop/<code>/like` public count; `PUT` and `DELETE` toggle one like per account.
- `GET /v1/workshop/<code>/scores` returns all-time top five and the signed-in caller's best. `POST` requires sign in and submits `{score, seconds, accuracy, killed, total}`. Score is 0 to 1 billion, seconds 0 to 86400, accuracy 0 to 1, and killed and total are integers from 0 to 1 million with killed at most total. Higher score wins, then lower seconds.
- `GET /v1/workshop/<code>/scores?period=rolling&limit=10` returns `top`, `playerCount` and `best` for the last 14 days. Limit defaults to 5 and accepts 5 to 100. Each account keeps its best active score; score is rounded to an integer and seconds to two decimals. Ranked drill entries in the top ten include a `run` availability flag.
- For approved ranked drills during a configured active season, the rolling response also includes `season`: `{index, endsAt, minPlayers: 30, playerCount, top, best}`. Seasons last seven days. The requested limit applies to `top`; `best` is the signed-in player's row even outside that limit, or null. Rows contain only `name`, `rank`, `score`, `seconds`, and `createdUtc`.
- A changed rolling best on a ranked drill that places in the top ten returns a `runTicket` from the score POST. The ticket belongs to that account and score, is usable once, and becomes invalid when the score expires, is replaced, or leaves the top ten. `POST /v1/workshop/<code>/run` requires sign in, `X-Run-Ticket`, and JSON `{run: "<base64 gzip>"}`. It returns `{kept: true}`. The gzip contains UTF-8 JSON `{version: 1, seed, inputs}` or `{version: 2, seed, inputs, agent, movementRuleset}`. For v2, agent is one of `none`, `jett`, `neon`, `chamber`, `reyna`, `iso`, or `raze`, and movementRuleset is `valorant` or `upstream`. Seed is an unsigned 32-bit integer and inputs is a nonempty array of at most 460800 validated input records (see `replay.mjs` for fields). The request limit is 5,593,432 bytes, compressed data at most 4 MiB, and expanded JSON at most 64 MiB. `GET /v1/workshop/<code>/run?place=1` is public for places 1 to 10 and returns `{gz: "<base64 gzip>"}` while the score remains eligible. A replacement score clears its replay.
- `POST /v1/moderation/<code>` `{status, note}` with `X-Workshop-Admin` approves, rejects or
  hides a drill.

The service binds `127.0.0.1` only. nginx is the sole public ingress. Scores are validated
for type and range; the client still applies local eligibility rules. The service does not
simulate replay inputs to verify scores.

## Configuration

Secrets live in `/etc/aimval/workshop.env` (root:www-data 0640), never in Git:

```
PORT=7411
WORKSHOP_DB=/srv/aimval-workshop/workshop.db
DISCORD_CLIENT_ID=
DISCORD_CLIENT_SECRET=
DISCORD_REDIRECT_URI=http://127.0.0.1:7420/api/local/workshop/oauth/callback
WORKSHOP_ADMIN_TOKEN=
WORKSHOP_MAPS=
WORKSHOP_SEASON_START=
```

`WORKSHOP_SEASON_START` is optional and disabled when empty. Set it to a UTC timestamp ending in `Z` to enable consecutive seven-day seasons. Approved ranked drills record season bests. The session response includes `user.season` and `user.buddies`: completed seasons with at least 30 players award immortal to the top ten and radiant to first place. Rewards are deduplicated by buddy ID.

`WORKSHOP_MAPS` is optional and falls back to the ids in `data/maps.json`. Discord sign in
stays disabled until a new AimVal Workshop Discord application exists and its id, secret and
exact redirect URI are set. Do not reuse upstream openVaim's Discord application.

## Deploy

1. Copy the repo to `/opt/aimval` and create `/srv/aimval-workshop` owned by www-data (0700).
2. Install `deploy/aimval-workshop.service` in `/etc/systemd/system`, `daemon-reload`, enable
   and start it.
3. Copy `deploy/nginx.conf` to `/etc/nginx/snippets/aimval-workshop.conf`.
   Add `include /etc/nginx/snippets/aimval-workshop.conf;` inside the bambooz.dev TLS block,
   run `nginx -t`, then reload nginx.
4. Verify `curl -s https://bambooz.dev/aimval/workshop/v1/health` and one loopback request.
5. Back up the SQLite database daily with an online backup to
   `/home/ubuntu/backups/aimval-workshop/`, keeping 14 daily and 8 weekly copies.

## Checks

`node --test services/workshop/test/workshop.test.js`
