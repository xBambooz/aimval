import { writeFileSync } from 'node:fs';
import { join } from 'node:path';

export function egg(pelican) {
    const startup = 'AIMVAL_STATE=/home/container/state sh release/start.sh';
    const install = [
        '#!/bin/bash','set -euo pipefail','cd /mnt/server',
        'apt-get update && apt-get install -y --no-install-recommends ca-certificates curl',
        '[[ "$PACKAGE_SHA256" =~ ^[a-fA-F0-9]{64}$ ]]',
        'work=$(mktemp -d ./install.XXXXXXXX)',
        'curl -fsSL --proto "=https" --proto-redir "=https" -o "$work/server.tar.gz" "$PACKAGE_URL"',
        'printf "%s  %s\\n" "$PACKAGE_SHA256" "$work/server.tar.gz" | sha256sum -c -',
        'mkdir "$work/release"',
        'tar --no-same-owner -xzf "$work/server.tar.gz" -C "$work/release"',
        'test -f "$work/release/services/hosting/main.mjs"',
        'chmod 755 "$work/release/aimval_server" "$work/release/start.sh"',
        'if test -d release; then mv release "$work/previous"; fi',
        'mv "$work/release" release'
    ].join('\n');
    const variables = [
        ['Package URL','PACKAGE_URL','','required|string|url',false],
        ['Package SHA256','PACKAGE_SHA256','','required|string|size:64',false],
        ['Accept server terms','ACCEPT_TERMS','no','required|in:yes,no',true],
        ['Remote management','REMOTE_MANAGEMENT','no','required|in:yes,no',true]
    ].map(([name,env_variable,default_value,rules,user_editable]) => ({
        name,env_variable,default_value,user_editable,user_viewable:true,description:
            env_variable === 'ACCEPT_TERMS' ? 'Read README.md before choosing yes.' : name,
        rules:pelican ? rules.split('|') : rules,field_type:'text'
    }));
    return {_comment:'AimVal community server',meta:{version:pelican ? 'PLCN_v3' : 'PTDL_v2',update_url:null},
        exported_at:'2026-12-12T00:00:00Z',name:'AimVal Duels',author:'hosting@bambooz.dev',
        description:'Linux x64 or ARM64. Install the matching release archive. Up to 64 players need 1 vCPU, 1 GB memory and 1 GB disk.',features:[],file_denylist:['state/host.key'],
        docker_images:{'Node 24':'ghcr.io/parkervcp/yolks:nodejs_24'},
        ...(pelican ? {uuid:'acbdc103-5b0f-43ee-b512-7826f39c87bc',tags:[],icon:null,startup_commands:{Default:startup}} : {startup}),
        config:{files:'{}',startup:JSON.stringify({done:'AimVal manager ready'}),logs:'{}',stop:'quit'},
        scripts:{installation:{script:install,container:'debian:bookworm-slim',entrypoint:'bash'}},variables};
}
if (import.meta.main) for (const panel of ['pelican','pterodactyl'])
    writeFileSync(join(process.argv[2],panel + '.json'),JSON.stringify(egg(panel === 'pelican'),null,2));
