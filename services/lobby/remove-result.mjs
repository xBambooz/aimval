// With the lobby stopped, run node remove-result.mjs <result key> using its STATE_DIRECTORY.
import { accountsService } from './accounts.mjs';

const stateDirectory = process.env.STATE_DIRECTORY;
const key = process.argv[2];
if (!stateDirectory || !/^[a-f0-9]{64}$/.test(key)) {
    throw Error('Set STATE_DIRECTORY and supply the result key');
}
accountsService({ now: Date.now, stateDirectory }).remove(key);
