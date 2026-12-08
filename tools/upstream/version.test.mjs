import assert from 'node:assert/strict';
import { upstreamDir, upstreamVersion } from './lib.mjs';

const dir = upstreamDir({});
assert.equal(upstreamVersion(dir, '91eb5be6415a952ccb07fec2aa953f56569d221a'), '1.5.0');
assert.equal(upstreamVersion(dir, 'e2f5531ba33e34bb390e385004837c1530881569'), '1.5.1');
console.log('Upstream release version checks passed');
