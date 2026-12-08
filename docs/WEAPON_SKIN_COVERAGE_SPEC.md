# Weapon and skin coverage spec

Status: partial inventory against AimVal 00c17186 and openVaim v1.5.1 on 2026-12-08. The Collection comparison below is verified from `game/screens/collection_catalog.cpp` and upstream `app/collection.js`. It does not prove model, animation, inspect, audio, VFX or icon playback. Those columns require the audit in batch 1 before implementation can be called complete.

## Finding

The Collection catalogs differ even before checking runtime assets. AimVal's catalog combines hardcoded rows with local `data/skins/registry.json` variants that have a viewmodel pack. Upstream's catalog is in `app/collection.js`. Some names have different local IDs, so a string mismatch alone is not proof of a missing visual. `tools/release/publish.mjs` lines 232 to 250 imports pinned viewmodels and checks loadout IDs, except Frenzy, which its comment says is absent from the pinned upstream. Presence of a pack does not prove that its animation or effects work.

## Collection comparison

| Weapon | Upstream selections missing from AimVal's hardcoded catalog | Evidence and limits |
|---|---|---|
| Ghost | Phaseguard Ghost | Upstream `collection.js` Ghost list; model and all other surfaces unverified. |
| Sheriff | Kuronami White and Black/Red | Default, Singularity and Arcane are listed on both sides; actual model availability unverified. |
| Vandal | Champions MVP, VCT 2025, Prime Standard/Orange/Blue/Yellow, Singularity, Rogue White/Standard, Evori Pink, Solarstride Blue/Purple, Prelude | AimVal also adds registry skins when packs exist. Compare the local Prelude variants with upstream Prelude before treating them as equivalent. |
| Phantom | Oni and Mystbloom Pink/Blue/Orange/Purple | Default, BlastX, Recon, Recon Red and Helix are listed on both sides. Runtime coverage unverified. |
| Guardian | None by catalog name | Default and Prime are listed on both sides; model, effects, sound and icons unverified. |
| Operator | None by catalog name | Default and Rogue are listed on both sides; model, effects, sound and icons unverified. |
| Melee | VCT 2025 Karambit Standard/CN/Pacific/Americas/EMEA and MVP versions, Prime Kunai Blue/Orange/Cyan/Yellow, Phaseguard Splitter Orange/Blue/Black/Gold | Jade Sword is a separate local registry family. Existing melee rows still need runtime and asset checks. |

Other weapons are not listed in either Collection catalog. The buy menu grouping in `docs/DUEL_BUY_MENU_SPEC.md` includes sidearms, SMGs, shotguns, rifles, snipers and machine guns. The per-weapon first-person model and animation inventory for these groups is unfinished. `game/screens/combat_report.hpp` currently maps only Vandal and Phantom weapon textures, as documented in `docs/DUEL_COMBAT_REPORT_ICONS_SPEC.md`. `apps/client/ingame_hud.cpp` lines 495 to 497 lists more weapon icon IDs; listing an ID is not proof of a resolved image.

## Target behavior

Every weapon available in drills or Duels has its own correct first-person model, equip, idle, fire, reload and inspect behavior where applicable. Every upstream Collection skin and variant has its applicable model, animation, audio, VFX and Collection art. Combat report and buy menu show the correct weapon icon for each weapon. A missing asset must have an explicit fallback and must not silently make a different gun appear to be supported.

## Batches

1. Expand the table into one row per weapon and skin variant. Record source ID, AimVal ID, model pack, equip/reload/inspect clips, action and kill audio, VFX, Collection art, combat report icon and buy icon as present, missing, not applicable or unverified. Check pinned upstream assets and native loaders, then repeat against v1.5.1. Record exact paths and use actual runtime checks for playback. Treat differing IDs and shared variant binaries explicitly.
2. Add missing base models and animation mappings. Trace `apps/import`, `engine/render/viewmodel`, the loadout rules and release validation together. Investigate Frenzy against the asset index instead of assuming upstream has a model. Wire every eligible weapon in drills and Duels.
3. Port each missing skin family. Start with `python tools/asset_index/assetdb.py skin <display name>` and `plan`, inspect exported JSON with `tools/fmodel_inspect.py`, then use or extend the profile-driven `tools/skins/import-skin.cjs` pipeline. Register variants, VFX and audio using `docs/SKINS_ADDING.md`; native shader or effect gaps require separate implementation and verification.
4. Resolve Collection art and weapon icons through file layers. Extend `combat_report_weapon_texture` and the buy menu mapping for the full weapon set. Check packaged assets in `tools/release/publish.mjs`, including its explicit local-family allowlist and required files.
5. Test each matrix row for selection, equip, fire, reload, inspect, applicable VFX and SFX, Collection image and both icon surfaces. Check both a drill and a Duel and the installed build. Do not mark an individual row complete merely because its source asset exists.

## Parity check

Use the same selected skin and base weapon in drills and Duels. Both modes must show the correct combat report and buy menu icon. The full model and icon status is unverified until batch 1 is completed.

## Open questions

1. For weapon models absent from openVaim, should AimVal import the VALORANT equivalent? Recommended: yes, as requested, using the repository asset index and importer workflow.
