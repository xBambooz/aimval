# openVaim 1.5.1 update spec

Status: partial research against AimVal 00c17186, upstream 91eb5be and upstream tag v1.5.1 on 2026-12-08. The per-skin and per-weapon inventory is unfinished; see the coverage spec when it is written.

## Finding

`upstream.lock.json` pins 1.5.0 at `91eb5be6415a952ccb07fec2aa953f56569d221a`. In the local upstream repository, v1.5.1 resolves to merge commit `e2f5531ba33e34bb390e385004837c1530881569`, containing release commit `24916a8`. `CHANGELOG.md` has no diff between these commits and does not describe this release. Use the Git diff, not the changelog, as the evidence for this update.

## What changed upstream

`git diff 91eb5be v1.5.1` shows 174 changed files under `app`, `data` and `scripts`. The release adds Mystbloom Phantom in pink, blue, orange and purple and Phaseguard Splitter in orange, blue, black and gold. Their selection entries are in the changed `app/local-customization.js`; Collection artwork is under `app/site/aim-ui/collection/`.

The added Mystbloom files include a viewmodel binary and equip animation, per-variant manifests and maps, reflex and silencer textures, an ADS ring, equip and reload audio, five fire clips and five kill sounds and images. The added Phaseguard files include viewmodel, equip and motion packs, per-variant manifests and textures, Collection artwork, and equip, inspect, attack and heavy sounds. These are file-presence findings, not proof that every animation, effect or sound plays correctly in AimVal.

Other changes include fast Vandal equip assets, changes to existing equip manifests and melee action manifests, `oni-runtime.mjs`, `gaia-runtime.mjs`, `prime-kunai.mjs`, `untoned-fx.mjs`, `vct-sigil-materials.mjs`, bot and ability modules, playlist round length code, video settings, and update packaging. The importer files `app/valorant-import.js`, `app/valorant-import-ui.js` and `app/valorant-import-ipc.js`, loading CSS and `CHANGELOG.md` do not differ in this comparison. The effect of each changed module on AimVal is not yet established.

## AimVal today

`data/skins/registry.json` contains local families Champions 2024 Jade Sword, Prelude to Chaos Vandal and Kuronami Vandal. That registry does not by itself enumerate all upstream models. `tools/skins/import-skin.cjs` builds local skin outputs from a profile; `docs/SKINS_ADDING.md` documents extraction, material, animation, VFX and audio steps. `tools/release/publish.mjs` checks its upstream inventory against the lock, classifies upstream files, and separately limits local development assets to explicit families. A lock update alone does not establish runtime or shipping coverage.

## Target behavior

Update the pinned content and support every upstream 1.5.1 weapon and skin in drills and Duels, with applicable animations, inspect, audio, VFX and icons. Preserve current AimVal behavior and validate existing variants after upstream animation and runtime changes. The complete coverage matrix is a prerequisite, not an inferred result of the diff.

## Batches

1. Enumerate v1.5.1 selectable weapon and skin IDs from upstream code and assets, and map each to AimVal selection, model pack, animations, VFX, audio and each icon surface. Distinguish absent, present and unverified. Record the full matrix in `docs/WEAPON_SKIN_COVERAGE_SPEC.md`.
2. Review changed upstream modules and data for native equivalents, including fast equip, melee action timings, bot and ability changes and playlist length. Separately identify features that do not apply to the native client. Update the upstream lock and regenerate its inventory with the existing upstream tooling only after that review.
3. Port the two new families and outstanding 1.5.0 coverage in the order of the matrix. Resolve assets through the existing asset index and importer pipeline. Test variant-specific rendering and audio rather than inferring playback from file names.
4. Update release classification and local asset selection as needed. Check installed content as well as development content; test drill and Duel selection, inspect, attacks, audio, VFX, Collection, combat report and buy menu for every supported row.

## Parity check

The same selected cosmetic must resolve in a drill and a Duel, including reload, inspect and action effects. Inventory, runtime coverage and installed build coverage remain unverified until the matrix and tests are complete.

## Open questions

1. Should new upstream updater behavior be ported to AimVal's separate launcher? Recommended: assess it separately after the content update, since AimVal has its own release pipeline.
