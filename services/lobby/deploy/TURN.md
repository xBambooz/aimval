# Cloudflare TURN credentials on the VPS

The lobby reads the permanent TURN key from systemd credentials. It is never read from the
environment, the checkout, command line arguments or logs. Without the two files the lobby still
runs and Quick Host reports relay unavailable. A present but invalid value also disables relay and
logs one redacted line, and nothing weaker takes over.

Placeholders: KEY_ID is the 32 character hex key ID, KEY_SECRET is the key secret.

## One time setup

Run as root on the VPS, outside the checkout and the deploy tree.

    install -d -m 0700 -o root -g root /etc/aimval/credentials
    umask 0077
    read -r -p 'TURN key ID: ' KEY_ID && printf '%s' "$KEY_ID" > /etc/aimval/credentials/cf-turn-key-id
    read -r -s -p 'TURN key secret: ' KEY_SECRET && printf '%s' "$KEY_SECRET" > /etc/aimval/credentials/cf-turn-key-token
    unset KEY_ID KEY_SECRET
    chown root:root /etc/aimval/credentials/cf-turn-key-*
    chmod 0400 /etc/aimval/credentials/cf-turn-key-*
    install -D -m 0644 services/lobby/deploy/aimval-lobby-turn.conf \
        /etc/systemd/system/aimval-lobby.service.d/turn.conf
    systemctl daemon-reload && systemctl restart aimval-lobby

Typing the values at the prompts keeps them out of shell history and process lists. Do not put them
in /etc/aimval/lobby.env.

## Verify

    stat -c '%U:%G %a %n' /etc/aimval/credentials/cf-turn-key-*     # root:root 400
    systemctl show aimval-lobby -p LoadCredential
    curl -s -X POST https://bambooz.dev/aimval/lobby/quick -d '{"op":"caps"}'   # "relay":true

caps reports whether relay is configured. Real allocation is proven only by a relayed match.

## Rotate

1. Create a new TURN key in the Cloudflare dashboard (Realtime, TURN Server).
2. Overwrite both files with the new ID and secret using the setup commands.
3. `systemctl restart aimval-lobby`. Credentials issued from the old key stop working when it is deleted.
4. Delete the old key in the dashboard.

To switch relay off without touching the key, set `AIMVAL_TURN_DISABLED=1` in lobby.env and restart.
