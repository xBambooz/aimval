#!/bin/sh
set -eu
command -v curl >/dev/null && test -s /etc/ssl/certs/ca-certificates.crt || {
    echo "Install curl and ca-certificates in the runtime image." >&2
    exit 1
}
cd "$(dirname "$0")"
# A fresh copy of start.sh runs after an update replaced this folder.
if [ -z "${AIMVAL_UPDATED:-}" ] && node services/hosting/update.mjs; then
    AIMVAL_UPDATED=1 exec sh "$(pwd)/start.sh" "$@"
fi
if [ "${ACCEPT_TERMS:-}" = yes ]; then set -- "$@" --accept-terms; fi
if [ "${REMOTE_MANAGEMENT:-}" = yes ]; then set -- "$@" --management; fi
exec node services/hosting/main.mjs "$@"
