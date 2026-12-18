import { readFileSync } from 'node:fs';
import { createDiscordExchange } from './discord.mjs';
import { createWorkshop } from './workshop.mjs';

function loadMapNames() {
    try {
        const data = JSON.parse(readFileSync(new URL('../../data/maps.json', import.meta.url),
            'utf8'));
        return Object.fromEntries(Object.entries(data.maps ?? {}).map(([id, map]) =>
            [id, typeof map?.name === 'string' ? map.name : id]));
    } catch {
        return {};
    }
}

const clientId = process.env.DISCORD_CLIENT_ID ?? '';
const clientSecret = process.env.DISCORD_CLIENT_SECRET ?? '';
const mapNames = loadMapNames();
const workshop = createWorkshop({
    dbPath: process.env.WORKSHOP_DB ?? 'workshop.db',
    seasonStart: process.env.WORKSHOP_SEASON_START ?? '',
    maps: process.env.WORKSHOP_MAPS
        ? process.env.WORKSHOP_MAPS.split(',').map(value => value.trim()).filter(Boolean)
        : Object.keys(mapNames),
    mapNames,
    adminToken: process.env.WORKSHOP_ADMIN_TOKEN ?? '',
    discord: {
        clientId,
        clientSecret,
        redirectUri: process.env.DISCORD_REDIRECT_URI ??
            'http://127.0.0.1:7420/api/local/workshop/oauth/callback'
    },
    exchange: clientId && clientSecret
        ? createDiscordExchange({ clientId, clientSecret })
        : null
});

workshop.server.once('error', () => {
    console.error('AimVal workshop could not listen');
    process.exitCode = 1;
});
workshop.server.once('listening', () => {
    console.log(`AimVal workshop ready on HTTP port ${workshop.server.address().port}`);
});
workshop.listen(Number(process.env.PORT ?? 7411));
