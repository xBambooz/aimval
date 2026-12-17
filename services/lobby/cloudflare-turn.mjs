// Cloudflare Realtime managed TURN: mints short-lived credentials from a TURN key that never leaves
// the lobby. https://developers.cloudflare.com/realtime/turn/generate-credentials/
const keyIdFormat = /^[0-9a-f]{32}$/i;
// The pinned native transport (libjuice) only speaks UDP TURN, so TCP and TLS URLs are dropped.
const udpTurnUrl = /^turn:turn\.cloudflare\.com:\d{2,5}\?transport=udp$/;

export function cloudflareTurn({
    keyId = process.env.AIMVAL_CF_TURN_KEY_ID,
    token = process.env.AIMVAL_CF_TURN_KEY_TOKEN,
    fetchImpl = fetch,
    timeoutMs = 4000,
    origin = 'https://rtc.live.cloudflare.com'
} = {}) {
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
