export function seasonBuddies({ ranked, playerCount, place } = {}) {
    if (ranked !== true || !Number.isSafeInteger(playerCount) || playerCount < 30 ||
        !Number.isSafeInteger(place) || place < 1 || place > playerCount || place > 10) return [];
    return place === 1 ? ['immortal', 'radiant'] : ['immortal'];
}
