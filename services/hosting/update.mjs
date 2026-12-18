// Installs the newest Live Linux server before start.sh launches the manager.
// The feed is signed with the installer key; the archive must match its SHA-256.
// Usage: node update.mjs. Exit 0 installed an update, 1 already current, 2 check or install failed.
import { createHash, createPublicKey, verify } from 'node:crypto';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { basename, dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

export const feedUrl = 'https://github.com/xBambooz/aimval/releases/latest/download/AimVal-Server-Linux.json';
// Same key as apps/installer_common/public_key.hpp.
export const publicKey = '3216e16bd7e5180cc55be87d3044fa1a0e7e92c302a183b95c531a16835aafe8';
const archiveUrl = /^https:\/\/github\.com\/xBambooz\/aimval\/releases\/download\/v[0-9][0-9A-Za-z.-]*\/AimVal-Server-Linux-(x64|arm64)\.tar\.gz$/;

export function openFeed(envelope, key = publicKey) {
    const signature = envelope.subarray(0,128).toString('ascii');
    if (!/^[a-f0-9]{128}$/.test(signature) || envelope[128] !== 10) throw Error('Malformed update feed.');
    const body = envelope.subarray(129);
    const pub = createPublicKey({key:{kty:'OKP',crv:'Ed25519',x:Buffer.from(key,'hex').toString('base64url')},format:'jwk'});
    if (!verify(null,body,pub,Buffer.from(signature,'hex'))) throw Error('Update feed signature rejected.');
    const doc = JSON.parse(body);
    if (doc.product !== 'server-linux' || typeof doc.version !== 'string') throw Error('Not a Linux server feed.');
    return doc;
}

async function download(url) {
    const response = await fetch(url,{redirect:'follow',signal:AbortSignal.timeout(120000)});
    if (!response.ok) throw Error('Download failed with HTTP ' + response.status + '.');
    return Buffer.from(await response.arrayBuffer());
}

// release is the installed folder that holds catalog.json; it is replaced in place.
export async function update(release, {url = feedUrl, key = publicKey, arch = process.arch, get = download} = {}) {
    const installed = JSON.parse(readFileSync(join(release,'catalog.json'),'utf8')).version;
    const feed = openFeed(await get(url), key);
    if (feed.version === installed) return false;
    const target = feed.packages?.['linux-' + arch];
    if (!target) throw Error('No Linux ' + arch + ' server in AimVal ' + feed.version + '.');
    if (!archiveUrl.test(target.url) || !/^[a-f0-9]{64}$/.test(target.sha256)) throw Error('Invalid update package.');
    console.log('Installing AimVal server ' + feed.version + '.');
    const archive = await get(target.url);
    if (createHash('sha256').update(archive).digest('hex') !== target.sha256) throw Error('Update package checksum mismatch.');
    const work = mkdtempSync(join(dirname(release),'update.'));
    try {
        writeFileSync(join(work,'server.tar.gz'),archive);
        const next = join(work,'release');
        mkdirSync(next);
        const tar = spawnSync('tar',['--no-same-owner','-xzf','server.tar.gz','-C','release'],{cwd:work,stdio:'inherit'});
        if (tar.status !== 0 || !existsSync(join(next,'services/hosting/main.mjs'))) throw Error('Update package is incomplete.');
        const previous = join(dirname(release),basename(release) + '.previous');
        rmSync(previous,{recursive:true,force:true});
        renameSync(release,previous);
        renameSync(next,release);
    } finally {
        rmSync(work,{recursive:true,force:true});
    }
    return true;
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
    const release = fileURLToPath(new URL('../../',import.meta.url));
    update(release.replace(/[\\/]$/,'')).then(done => process.exit(done ? 0 : 1), e => {
        console.error('Update check failed: ' + e.message + ' Starting the installed version.');
        process.exit(2);
    });
}
