#!/bin/sh
set -eu
command -v curl >/dev/null && test -s /etc/ssl/certs/ca-certificates.crt || {
    echo "Install curl and ca-certificates in the runtime image." >&2
    exit 1
}
cd "$(dirname "$0")"
if [ "${ACCEPT_TERMS:-}" = yes ]; then set -- "$@" --accept-terms; fi
if [ "${REMOTE_MANAGEMENT:-}" = yes ]; then set -- "$@" --management; fi
exec node services/hosting/main.mjs "$@"
