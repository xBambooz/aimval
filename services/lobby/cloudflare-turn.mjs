// Cloudflare Realtime managed TURN: mints short-lived credentials from a TURN key that never leaves
// the lobby. https://developers.cloudflare.com/realtime/turn/generate-credentials/
import { readFileSync } from 'node:fs';
import { join } from 'node:path';

const keyIdFormat = /^[0-9a-f]{32}$/i;
// The pinned native transport (libjuice) only speaks UDP TURN, so TCP and TLS URLs are dropped.
const udpTurnUrl = /^turn:turn\.cloudflare\.com:\d{2,5}\?transport=udp$/;

const credentialNames = { keyId: 'cf-turn-key-id', token: 'cf-turn-key-token' };

// The permanent key lives in root-only files that systemd LoadCredential= exposes under
// CREDENTIALS_DIRECTORY. It is never read from the environment, argv or the deploy tree.
// Returns null when nothing is configured and { broken: true } when a configured value is unusable,
// so a bad secret fails closed (relay unavailable) instead of falling back to anything weaker.
export function loadTurnCredentials(directory = process.env.CREDENTIALS_DIRECTORY, read = readFileSync) {
    if (!directory) return null;
    const values = {};
    let present = 0;
    for (const [field, name] of Object.entries(credentialNames)) {
        try {
            const text = read(join(directory, name), 'utf8');
            ++present;
            values[field] = typeof text === 'string' && text.length <= 256 ? text.trim() : '';
        } catch (error) {
            if (error?.code !== 'ENOENT') ++present;
        }
    }
    if (present === 0) return null;
    const usable = keyIdFormat.test(values.keyId ?? '') && (values.token?.length ?? 0) >= 32;
    return usable ? values : { broken: true };
}

const brokenProvider = {
    broken: true,
    async generate() { throw new Error('Cloudflare TURN credentials are missing or invalid'); },
    async revoke() { throw new Error('Cloudflare TURN credentials are missing or invalid'); }
};

export function cloudflareTurn({
    credentials = loadTurnCredentials(),
    keyId = credentials?.keyId,
    token = credentials?.token,
    fetchImpl = fetch,
    timeoutMs = 4000,
    origin = 'https://rtc.live.cloudflare.com'
} = {}) {
    if (credentials?.broken) {
        console.error('Cloudflare TURN credentials are present but invalid, relay is disabled');
        return brokenProvider;
    }
    if (!keyIdFormat.test(keyId ?? '') || typeof token !== 'string' || token.length < 32) return null;
    const base = `${origin}/v1/turn/keys/${keyId}/credentials`;
    const headers = { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' };

    async function call(path, body) {
        const response = await fetchImpl(base + path, {
            method: 'POST', headers, body, redirect: 'error', signal: AbortSignal.timeout(timeoutMs)
        });
        if (!response.ok) throw new Error(`Cloudflare TURN returned ${response.status}`);
        return response;
    }

    return {
        // identifier groups usage in Cloudflare analytics: 32 ASCII characters, no personal data.
        async generate(ttl, identifier) {
            const response = await call('/generate-ice-servers', JSON.stringify({
                ttl, customIdentifier: String(identifier).slice(0, 32)
            }));
            const list = (await response.json())?.iceServers;
            const entry = Array.isArray(list) ? list.find(item =>
                typeof item?.username === 'string' && typeof item?.credential === 'string') : null;
            const urls = Array.isArray(entry?.urls) ? entry.urls.filter(url => udpTurnUrl.test(url)) : [];
            if (!entry || !urls.length) throw new Error('Cloudflare TURN returned no usable UDP relay');
            return { urls, username: entry.username, credential: entry.credential };
        },
        async revoke(username) {
            await call(`/${encodeURIComponent(username)}/revoke`);
        }
    };
}
