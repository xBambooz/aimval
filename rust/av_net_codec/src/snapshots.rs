use crate::events::{
    read_events, read_identity, write_events, write_identity, DuelEnd, DuelPhase, EventBatch,
    RoomEvent, MAX_DUEL_MAP_ID, MAX_DUEL_SCENE_ID, MAX_DUEL_WEAPON_ID,
};
use crate::transport::{Tick, MAX_SEALED_BODY};
use bytes::{Buf, BufMut, BytesMut};

pub const ROOM_CAPACITY: usize = 2;
pub const PLAYER_FIELD_COUNT: usize = 40;
pub const MISSING_REACTION: u32 = 0xffff_ffff;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct WeaponSnapshot {
    pub stance: u8,
    pub slot: u8,
    pub zoom: u8,
    pub burst: u8,
    pub magazine: u16,
    pub ads: u16,
    pub reload: u16,
    pub equip: u16,
    pub zoom_lock: u16,
    pub health: u16,
    pub armor: u16,
    pub magazines: u32,
    pub fire_age: u16,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct PlayerState {
    pub id: u64,
    pub pos: [f64; 3],
    pub vel: [f64; 3],
    pub yaw: f64,
    pub pitch: f64,
    pub crouch_amount: f64,
    pub grounded: bool,
    pub stationary_ticks: u64,
    pub jump_start_y: f64,
    pub jump_high_y: f64,
    pub land_slow_elapsed: f64,
    pub land_slow_intensity: f64,
    pub hit_tag_type: i8,
    pub hit_tag_elapsed: f64,
    pub in_kill_volume: bool,
    pub rope_index: i16,
    pub rope_t: f64,
    pub rope_ticks: u32,
    pub rope_offset_x: f64,
    pub rope_offset_y: f64,
    pub rope_offset_z: f64,
    pub rope_speed: f64,
    pub rope_pull: f64,
    pub weapon: WeaponSnapshot,
}

impl Default for PlayerState {
    fn default() -> Self {
        Self {
            id: 0,
            pos: [0.0; 3],
            vel: [0.0; 3],
            yaw: 0.0,
            pitch: 0.0,
            crouch_amount: 0.0,
            grounded: true,
            stationary_ticks: 0,
            jump_start_y: 0.0,
            jump_high_y: 0.0,
            land_slow_elapsed: 0.0,
            land_slow_intensity: 0.0,
            hit_tag_type: -1,
            hit_tag_elapsed: 0.0,
            in_kill_volume: false,
            rope_index: -1,
            rope_t: 0.0,
            rope_ticks: 1 << 24,
            rope_offset_x: 0.0,
            rope_offset_y: 0.0,
            rope_offset_z: 0.0,
            rope_speed: 0.0,
            rope_pull: 0.0,
            weapon: WeaponSnapshot::default(),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct DuelShotStats {
    pub fired: bool,
    pub hit: bool,
    pub counter_strafe: bool,
    pub zone_hits: [u16; 3],
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DuelResult {
    pub round: u32,
    pub setup: u16,
    pub winner: u8,
    pub damage: [u16; 2],
    pub reaction: [u32; 2],
    pub duration: u32,
    pub reason: DuelEnd,
    pub scene: Vec<u8>,
    pub shots: [DuelShotStats; 2],
    pub map: Vec<u8>,
    pub map_generation: u32,
}

impl Default for DuelResult {
    fn default() -> Self {
        Self {
            round: 0,
            setup: 0,
            winner: 0,
            damage: [0; 2],
            reaction: [MISSING_REACTION, MISSING_REACTION],
            duration: 0,
            reason: DuelEnd::Timeout,
            scene: Vec::new(),
            shots: [DuelShotStats::default(); 2],
            map: Vec::new(),
            map_generation: 0,
        }
    }
}

pub const MAX_DUEL_SMOKES: usize = 6;

/// A scene smoke: agent index, centre in millimeters and the tick it forms.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct DuelSmoke {
    pub agent: u8,
    pub position: [i32; 3],
    pub form: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DuelState {
    pub phase: DuelPhase,
    pub round: u32,
    pub deadline: Tick,
    pub slot: u8,
    pub attacker: bool,
    pub peek: [i32; 2],
    pub enemy_pulse: [i32; 2],
    pub score: [u32; 2],
    pub result: DuelResult,
    pub paused: bool,
    pub votes: u8,
    pub flags: u8,
    pub map_generation: u32,
    pub load_id: u32,
    pub scene_limit: u16,
    pub death_tick: Tick,
    pub next_freeze: Tick,
    pub round_clock: Tick,
    pub map: Vec<u8>,
    pub loading_map: Vec<u8>,
    pub weapon: Vec<u8>,
    pub flag_failures: u8,
    pub any_loadout: bool,
    pub other_weapon: Vec<u8>,
    pub death_region: [u8; 2],
    pub death_damage: [u8; 2],
    pub death_from: [i8; 2],
    pub smokes: Vec<DuelSmoke>,
    pub blind_from: u32,
    pub blind_until: u32,
}

impl Default for DuelState {
    fn default() -> Self {
        Self {
            phase: DuelPhase::Waiting,
            round: 0,
            deadline: 0,
            slot: 0,
            attacker: false,
            peek: [0; 2],
            enemy_pulse: [0; 2],
            score: [0; 2],
            result: DuelResult::default(),
            paused: false,
            votes: 0,
            flags: 0,
            map_generation: 0,
            load_id: 0,
            scene_limit: 0,
            death_tick: 0,
            next_freeze: 0,
            round_clock: 0,
            map: Vec::new(),
            loading_map: Vec::new(),
            weapon: Vec::new(),
            flag_failures: 0,
            any_loadout: false,
            other_weapon: Vec::new(),
            death_region: [1; 2],
            death_damage: [0; 2],
            death_from: [0; 2],
            smokes: Vec::new(),
            blind_from: 0,
            blind_until: 0,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Default)]
pub struct Snapshot {
    pub tick: Tick,
    pub players: [PlayerState; ROOM_CAPACITY],
    pub duel: Option<DuelState>,
    pub generation: u32,
    pub arena_waiting: bool,
    pub map_doors: u32,
}

fn put_f64_if_changed(
    buf: &mut BytesMut,
    val: f64,
    prev: f64,
    mask: &mut Mask,
) {
    if val != prev {
        buf.put_u64_le(val.to_bits());
        mask.set();
    }
    mask.bit += 1;
}

fn put_u64_if_changed(
    buf: &mut BytesMut,
    val: u64,
    prev: u64,
    mask: &mut Mask,
) {
    if val != prev {
        buf.put_u64_le(val);
        mask.set();
    }
    mask.bit += 1;
}

fn put_u32_if_changed(
    buf: &mut BytesMut,
    val: u32,
    prev: u32,
    mask: &mut Mask,
) {
    if val != prev {
        buf.put_u32_le(val);
        mask.set();
    }
    mask.bit += 1;
}

fn put_u16_if_changed(
    buf: &mut BytesMut,
    val: u16,
    prev: u16,
    mask: &mut Mask,
) {
    if val != prev {
        buf.put_u16_le(val);
        mask.set();
    }
    mask.bit += 1;
}

fn put_u8_if_changed(
    buf: &mut BytesMut,
    val: u8,
    prev: u8,
    mask: &mut Mask,
) {
    if val != prev {
        buf.put_u8(val);
        mask.set();
    }
    mask.bit += 1;
}

fn put_i8_if_changed(
    buf: &mut BytesMut,
    val: i8,
    prev: i8,
    mask: &mut Mask,
) {
    if val != prev {
        buf.put_i8(val);
        mask.set();
    }
    mask.bit += 1;
}

fn put_i16_if_changed(
    buf: &mut BytesMut,
    val: i16,
    prev: i16,
    mask: &mut Mask,
) {
    if val != prev {
        buf.put_i16_le(val);
        mask.set();
    }
    mask.bit += 1;
}

fn put_bool_if_changed(
    buf: &mut BytesMut,
    val: bool,
    prev: bool,
    mask: &mut Mask,
) {
    if val != prev {
        buf.put_u8(u8::from(val));
        mask.set();
    }
    mask.bit += 1;
}

/// Two mask words cover ROOM_CAPACITY players at PLAYER_FIELD_COUNT fields each.
struct Mask {
    words: [u64; 2],
    bit: usize,
}

impl Mask {
    fn new() -> Self {
        Self { words: [0; 2], bit: 0 }
    }

    fn set(&mut self) {
        self.words[self.bit / 64] |= 1u64 << (self.bit % 64);
    }

    fn take(&mut self) -> bool {
        let set = (self.words[self.bit / 64] & (1u64 << (self.bit % 64))) != 0;
        self.bit += 1;
        set
    }
}

fn encode_player_delta(
    buf: &mut BytesMut,
    p: &PlayerState,
    prev: &PlayerState,
    mask: &mut Mask,
) {
    put_u64_if_changed(buf, p.id, prev.id, mask);
    put_f64_if_changed(buf, p.pos[0], prev.pos[0], mask);
    put_f64_if_changed(buf, p.pos[1], prev.pos[1], mask);
    put_f64_if_changed(buf, p.pos[2], prev.pos[2], mask);
    put_f64_if_changed(buf, p.vel[0], prev.vel[0], mask);
    put_f64_if_changed(buf, p.vel[1], prev.vel[1], mask);
    put_f64_if_changed(buf, p.vel[2], prev.vel[2], mask);
    put_f64_if_changed(buf, p.yaw, prev.yaw, mask);
    put_f64_if_changed(buf, p.pitch, prev.pitch, mask);
    put_f64_if_changed(buf, p.crouch_amount, prev.crouch_amount, mask);
    put_bool_if_changed(buf, p.grounded, prev.grounded, mask);
    put_u64_if_changed(buf, p.stationary_ticks, prev.stationary_ticks, mask);
    put_f64_if_changed(buf, p.jump_start_y, prev.jump_start_y, mask);
    put_f64_if_changed(buf, p.jump_high_y, prev.jump_high_y, mask);
    put_f64_if_changed(buf, p.land_slow_elapsed, prev.land_slow_elapsed, mask);
    put_f64_if_changed(buf, p.land_slow_intensity, prev.land_slow_intensity, mask);
    put_i8_if_changed(buf, p.hit_tag_type, prev.hit_tag_type, mask);
    put_f64_if_changed(buf, p.hit_tag_elapsed, prev.hit_tag_elapsed, mask);
    put_bool_if_changed(buf, p.in_kill_volume, prev.in_kill_volume, mask);
    put_i16_if_changed(buf, p.rope_index, prev.rope_index, mask);
    put_f64_if_changed(buf, p.rope_t, prev.rope_t, mask);
    put_u32_if_changed(buf, p.rope_ticks, prev.rope_ticks, mask);
    put_f64_if_changed(buf, p.rope_offset_x, prev.rope_offset_x, mask);
    put_f64_if_changed(buf, p.rope_offset_y, prev.rope_offset_y, mask);
    put_f64_if_changed(buf, p.rope_offset_z, prev.rope_offset_z, mask);
    put_f64_if_changed(buf, p.rope_speed, prev.rope_speed, mask);
    put_f64_if_changed(buf, p.rope_pull, prev.rope_pull, mask);
    put_u8_if_changed(buf, p.weapon.stance, prev.weapon.stance, mask);
    put_u8_if_changed(buf, p.weapon.slot, prev.weapon.slot, mask);
    put_u8_if_changed(buf, p.weapon.zoom, prev.weapon.zoom, mask);
    put_u8_if_changed(buf, p.weapon.burst, prev.weapon.burst, mask);
    put_u16_if_changed(buf, p.weapon.magazine, prev.weapon.magazine, mask);
    put_u16_if_changed(buf, p.weapon.ads, prev.weapon.ads, mask);
    put_u16_if_changed(buf, p.weapon.reload, prev.weapon.reload, mask);
    put_u16_if_changed(buf, p.weapon.equip, prev.weapon.equip, mask);
    put_u16_if_changed(buf, p.weapon.zoom_lock, prev.weapon.zoom_lock, mask);
    put_u16_if_changed(buf, p.weapon.health, prev.weapon.health, mask);
    put_u16_if_changed(buf, p.weapon.armor, prev.weapon.armor, mask);
    put_u32_if_changed(buf, p.weapon.magazines, prev.weapon.magazines, mask);
    put_u16_if_changed(buf, p.weapon.fire_age, prev.weapon.fire_age, mask);
}

fn get_f64_if_set(rest: &mut &[u8], val: &mut f64, mask: &mut Mask) -> bool {
    let set = mask.take();
    if !set {
        return true;
    }
    if rest.len() < 8 {
        return false;
    }
    let v = f64::from_bits(rest.get_u64_le());
    if !v.is_finite() {
        return false;
    }
    *val = v;
    true
}

fn get_u64_if_set(rest: &mut &[u8], val: &mut u64, mask: &mut Mask) -> bool {
    let set = mask.take();
    if !set {
        return true;
    }
    if rest.len() < 8 {
        return false;
    }
    *val = rest.get_u64_le();
    true
}

fn get_u32_if_set(rest: &mut &[u8], val: &mut u32, mask: &mut Mask) -> bool {
    let set = mask.take();
    if !set {
        return true;
    }
    if rest.len() < 4 {
        return false;
    }
    *val = rest.get_u32_le();
    true
}

fn get_u16_if_set(rest: &mut &[u8], val: &mut u16, mask: &mut Mask) -> bool {
    let set = mask.take();
    if !set {
        return true;
    }
    if rest.len() < 2 {
        return false;
    }
    *val = rest.get_u16_le();
    true
}

fn get_u8_if_set(rest: &mut &[u8], val: &mut u8, mask: &mut Mask) -> bool {
    let set = mask.take();
    if !set {
        return true;
    }
    if rest.is_empty() {
        return false;
    }
    *val = rest.get_u8();
    true
}

fn get_i8_if_set(rest: &mut &[u8], val: &mut i8, mask: &mut Mask) -> bool {
    let set = mask.take();
    if !set {
        return true;
    }
    if rest.is_empty() {
        return false;
    }
    *val = rest.get_i8();
    true
}

fn get_i16_if_set(rest: &mut &[u8], val: &mut i16, mask: &mut Mask) -> bool {
    let set = mask.take();
    if !set {
        return true;
    }
    if rest.len() < 2 {
        return false;
    }
    *val = rest.get_i16_le();
    true
}

fn get_bool_if_set(rest: &mut &[u8], val: &mut bool, mask: &mut Mask) -> bool {
    let set = mask.take();
    if !set {
        return true;
    }
    if rest.is_empty() {
        return false;
    }
    let b = rest.get_u8();
    if b > 1 {
        return false;
    }
    *val = b != 0;
    true
}

fn decode_player_delta(rest: &mut &[u8], p: &mut PlayerState, mask: &mut Mask) -> bool {
    let ok = get_u64_if_set(rest, &mut p.id, mask)
        && get_f64_if_set(rest, &mut p.pos[0], mask)
        && get_f64_if_set(rest, &mut p.pos[1], mask)
        && get_f64_if_set(rest, &mut p.pos[2], mask)
        && get_f64_if_set(rest, &mut p.vel[0], mask)
        && get_f64_if_set(rest, &mut p.vel[1], mask)
        && get_f64_if_set(rest, &mut p.vel[2], mask)
        && get_f64_if_set(rest, &mut p.yaw, mask)
        && get_f64_if_set(rest, &mut p.pitch, mask)
        && get_f64_if_set(rest, &mut p.crouch_amount, mask)
        && get_bool_if_set(rest, &mut p.grounded, mask)
        && get_u64_if_set(rest, &mut p.stationary_ticks, mask)
        && get_f64_if_set(rest, &mut p.jump_start_y, mask)
        && get_f64_if_set(rest, &mut p.jump_high_y, mask)
        && get_f64_if_set(rest, &mut p.land_slow_elapsed, mask)
        && get_f64_if_set(rest, &mut p.land_slow_intensity, mask)
        && get_i8_if_set(rest, &mut p.hit_tag_type, mask)
        && get_f64_if_set(rest, &mut p.hit_tag_elapsed, mask)
        && get_bool_if_set(rest, &mut p.in_kill_volume, mask)
        && get_i16_if_set(rest, &mut p.rope_index, mask)
        && get_f64_if_set(rest, &mut p.rope_t, mask)
        && get_u32_if_set(rest, &mut p.rope_ticks, mask)
        && get_f64_if_set(rest, &mut p.rope_offset_x, mask)
        && get_f64_if_set(rest, &mut p.rope_offset_y, mask)
        && get_f64_if_set(rest, &mut p.rope_offset_z, mask)
        && get_f64_if_set(rest, &mut p.rope_speed, mask)
        && get_f64_if_set(rest, &mut p.rope_pull, mask)
        && get_u8_if_set(rest, &mut p.weapon.stance, mask)
        && get_u8_if_set(rest, &mut p.weapon.slot, mask)
        && get_u8_if_set(rest, &mut p.weapon.zoom, mask)
        && get_u8_if_set(rest, &mut p.weapon.burst, mask)
        && get_u16_if_set(rest, &mut p.weapon.magazine, mask)
        && get_u16_if_set(rest, &mut p.weapon.ads, mask)
        && get_u16_if_set(rest, &mut p.weapon.reload, mask)
        && get_u16_if_set(rest, &mut p.weapon.equip, mask)
        && get_u16_if_set(rest, &mut p.weapon.zoom_lock, mask)
        && get_u16_if_set(rest, &mut p.weapon.health, mask)
        && get_u16_if_set(rest, &mut p.weapon.armor, mask)
        && get_u32_if_set(rest, &mut p.weapon.magazines, mask)
        && get_u16_if_set(rest, &mut p.weapon.fire_age, mask);
    ok && p.weapon.slot <= 3 && (-1..=2).contains(&p.hit_tag_type)
        && !(p.id == 0 && *p != PlayerState::default())
}

pub fn encode_snapshot(
    snapshot: &Snapshot,
    mut baseline: u64,
    prior: Option<&Snapshot>,
    event_through: u64,
    events: &[RoomEvent],
) -> (Vec<u8>, usize) {
    let default_snap = Snapshot::default();
    let prior_ref = match prior {
        Some(p) if baseline != 0 && p.generation == snapshot.generation => p,
        _ => {
            baseline = 0;
            &default_snap
        }
    };

    let mut body = BytesMut::with_capacity(512);
    let mask_index = body.len();
    body.put_u64_le(0);
    body.put_u64_le(0);

    let mut mask = Mask::new();
    for i in 0..ROOM_CAPACITY {
        encode_player_delta(
            &mut body,
            &snapshot.players[i],
            &prior_ref.players[i],
            &mut mask,
        );
    }
    body[mask_index..mask_index + 8].copy_from_slice(&mask.words[0].to_le_bytes());
    body[mask_index + 8..mask_index + 16].copy_from_slice(&mask.words[1].to_le_bytes());

    if let Some(d) = &snapshot.duel {
        body.put_u8(d.phase as u8);
        body.put_u32_le(d.round);
        body.put_u64_le(d.deadline);
        body.put_u8(d.slot);
        body.put_u8(u8::from(d.attacker));
        for v in d.peek {
            body.put_i32_le(v);
        }
        for v in d.enemy_pulse {
            body.put_i32_le(v);
        }
        for v in d.score {
            body.put_u32_le(v);
        }
        body.put_u32_le(d.result.round);
        body.put_u16_le(d.result.setup);
        body.put_u8(d.result.winner);
        for v in d.result.damage {
            body.put_u16_le(v);
        }
        for v in d.result.reaction {
            body.put_u32_le(v);
        }
        body.put_u32_le(d.result.duration);
        for s in &d.result.shots {
            body.put_u8(u8::from(s.fired));
            body.put_u8(u8::from(s.hit));
            body.put_u8(u8::from(s.counter_strafe));
            for z in s.zone_hits {
                body.put_u16_le(z);
            }
        }
        body.put_u8(u8::from(d.paused));
        body.put_u8(d.votes);
        body.put_u8(d.flags);
        body.put_u8(d.flag_failures);
        body.put_u8(d.result.reason as u8);
        write_identity(&mut body, &d.result.scene, MAX_DUEL_SCENE_ID);
        write_identity(&mut body, &d.result.map, MAX_DUEL_MAP_ID);
        body.put_u32_le(d.result.map_generation);
        body.put_u32_le(d.map_generation);
        body.put_u32_le(d.load_id);
        body.put_u16_le(d.scene_limit);
        body.put_u64_le(d.death_tick);
        body.put_u64_le(d.next_freeze);
        write_identity(&mut body, &d.map, MAX_DUEL_MAP_ID);
        write_identity(&mut body, &d.loading_map, MAX_DUEL_MAP_ID);
        write_identity(&mut body, &d.weapon, MAX_DUEL_WEAPON_ID);
        body.put_u8(u8::from(d.any_loadout));
        write_identity(&mut body, &d.other_weapon, MAX_DUEL_WEAPON_ID);
        for seat in 0..ROOM_CAPACITY {
            body.put_u8(d.death_region[seat]);
            body.put_u8(d.death_damage[seat]);
            body.put_i8(d.death_from[seat]);
        }
        let smoke_count = d.smokes.len().min(MAX_DUEL_SMOKES);
        body.put_u8(smoke_count as u8);
        for s in &d.smokes[..smoke_count] {
            body.put_u8(s.agent);
            for v in s.position {
                body.put_i32_le(v);
            }
            body.put_u32_le(s.form);
        }
    }

    const PREFIX_SIZE: usize = 8 + 8 + 4 + 1;
    const EVENT_HEADER: usize = 8 + 1;
    const RESERVED_BYTES: usize = 32;
    let door_bytes = if snapshot.map_doors == 0 { 0 } else { 4 };
    let blind_bytes = if snapshot.duel.as_ref().is_some_and(|d| d.blind_until > 0) { 8 } else { 0 };
    let round_clock = snapshot.duel.as_ref().map_or(0, |d| d.round_clock);
    let clock_bytes = if round_clock == 0 { 0 } else { 8 };
    let base_size = PREFIX_SIZE + body.len() + EVENT_HEADER + door_bytes + blind_bytes + clock_bytes;
    let event_bytes = (MAX_SEALED_BODY - RESERVED_BYTES).saturating_sub(base_size);

    let mut out = BytesMut::with_capacity(PREFIX_SIZE + EVENT_HEADER + body.len() + event_bytes);
    out.put_u64_le(snapshot.tick);
    out.put_u64_le(baseline);
    out.put_u32_le(snapshot.generation);
    out.put_u8(
        u8::from(snapshot.arena_waiting)
            | (u8::from(door_bytes != 0) << 1)
            | (u8::from(blind_bytes != 0) << 2)
            | (u8::from(clock_bytes != 0) << 3),
    );
    if door_bytes != 0 {
        out.put_u32_le(snapshot.map_doors);
    }
    if blind_bytes != 0 {
        let d = snapshot.duel.as_ref().unwrap();
        out.put_u32_le(d.blind_from);
        out.put_u32_le(d.blind_until);
    }
    if clock_bytes != 0 {
        out.put_u64_le(round_clock);
    }
    let written = write_events(&mut out, event_through, events, event_bytes);
    out.put_slice(&body);
    (out.to_vec(), written)
}

fn read_duel_shots(rest: &mut &[u8]) -> Option<[DuelShotStats; 2]> {
    let mut out = [DuelShotStats::default(); 2];
    for s in &mut out {
        if rest.len() < 9 {
            return None;
        }
        let fired = rest.get_u8();
        let hit = rest.get_u8();
        let counter_strafe = rest.get_u8();
        if fired > 1 || hit > 1 || counter_strafe > 1 {
            return None;
        }
        s.fired = fired != 0;
        s.hit = hit != 0;
        s.counter_strafe = counter_strafe != 0;
        for z in &mut s.zone_hits {
            *z = rest.get_u16_le();
        }
    }
    Some(out)
}

pub fn decode_snapshot<F>(
    mut rest: &[u8],
    lookup_baseline: F,
) -> Option<(Snapshot, EventBatch)>
where
    F: FnOnce(u64) -> Option<Snapshot>,
{
    if rest.len() < 21 {
        return None;
    }
    let tick = rest.get_u64_le();
    let baseline = rest.get_u64_le();
    let generation = rest.get_u32_le();
    let flags = rest.get_u8();
    if flags > 15 {
        return None;
    }
    let map_doors = if flags & 2 != 0 {
        if rest.len() < 4 {
            return None;
        }
        rest.get_u32_le()
    } else {
        0
    };
    let (blind_from, blind_until) = if flags & 4 != 0 {
        if rest.len() < 8 {
            return None;
        }
        (rest.get_u32_le(), rest.get_u32_le())
    } else {
        (0, 0)
    };
    let round_clock = if flags & 8 != 0 {
        if rest.len() < 8 {
            return None;
        }
        let clock = rest.get_u64_le();
        if clock == 0 || clock - 1 > tick {
            return None;
        }
        clock
    } else {
        0
    };
    let events = read_events(&mut rest, tick, generation)?;
    if rest.len() < 16 {
        return None;
    }
    let mut mask = Mask::new();
    mask.words[0] = rest.get_u64_le();
    mask.words[1] = rest.get_u64_le();
    let total_bits = (PLAYER_FIELD_COUNT * ROOM_CAPACITY) as u32;
    let used = total_bits.min(128) as usize;
    if used >= 64 && (mask.words[1] >> (used - 64)) != 0 {
        return None;
    }
    if used < 64 && (mask.words[0] >> used) != 0 {
        return None;
    }
    let prior = if baseline == 0 {
        Snapshot::default()
    } else {
        let p = lookup_baseline(baseline)?;
        if p.generation != generation {
            return None;
        }
        p
    };

    let mut players = prior.players;
    for player in &mut players {
        if !decode_player_delta(&mut rest, player, &mut mask) {
            return None;
        }
    }

    let duel = if !rest.is_empty() {
        if rest.len() < 73 {
            return None;
        }
        let phase = DuelPhase::from_u8(rest.get_u8())?;
        let round = rest.get_u32_le();
        let deadline = rest.get_u64_le();
        let slot = rest.get_u8();
        let attacker = rest.get_u8();
        if (slot as usize) >= ROOM_CAPACITY || attacker > 1 {
            return None;
        }
        let peek = [rest.get_i32_le(), rest.get_i32_le()];
        let enemy_pulse = [rest.get_i32_le(), rest.get_i32_le()];
        let score = [rest.get_u32_le(), rest.get_u32_le()];
        let res_round = rest.get_u32_le();
        let res_setup = rest.get_u16_le();
        let res_winner = rest.get_u8();
        if res_round > round || (res_winner as usize) > ROOM_CAPACITY {
            return None;
        }
        let res_damage = [rest.get_u16_le(), rest.get_u16_le()];
        let res_reaction = [rest.get_u32_le(), rest.get_u32_le()];
        let res_duration = rest.get_u32_le();
        let res_shots = read_duel_shots(&mut rest)?;
        if rest.len() < 5 {
            return None;
        }
        let paused = rest.get_u8();
        let votes = rest.get_u8();
        let flags = rest.get_u8();
        let flag_failures = rest.get_u8();
        let reason = DuelEnd::from_u8(rest.get_u8())?;
        if paused > 1 || votes > 3 || flags > 3 || flag_failures > 3 {
            return None;
        }
        let res_scene = read_identity(&mut rest, MAX_DUEL_SCENE_ID)?;
        let res_map = read_identity(&mut rest, MAX_DUEL_MAP_ID)?;
        if rest.len() < 30 {
            return None;
        }
        let res_map_generation = rest.get_u32_le();
        let map_generation = rest.get_u32_le();
        let load_id = rest.get_u32_le();
        let scene_limit = rest.get_u16_le();
        let death_tick = rest.get_u64_le();
        let next_freeze = rest.get_u64_le();
        let map = read_identity(&mut rest, MAX_DUEL_MAP_ID)?;
        let loading_map = read_identity(&mut rest, MAX_DUEL_MAP_ID)?;
        let weapon = read_identity(&mut rest, MAX_DUEL_WEAPON_ID)?;
        if rest.is_empty() {
            return None;
        }
        let any_loadout = rest.get_u8();
        if any_loadout > 1 {
            return None;
        }
        let other_weapon = read_identity(&mut rest, MAX_DUEL_WEAPON_ID)?;
        if rest.len() < ROOM_CAPACITY * 3 { return None; }
        let mut death_region = [0; 2];
        let mut death_damage = [0; 2];
        let mut death_from = [0; 2];
        for seat in 0..ROOM_CAPACITY {
            death_region[seat] = rest.get_u8();
            if death_region[seat] > 2 { return None; }
            death_damage[seat] = rest.get_u8();
            death_from[seat] = rest.get_i8();
        }
        if rest.is_empty() {
            return None;
        }
        let smoke_count = rest.get_u8() as usize;
        if smoke_count > MAX_DUEL_SMOKES || rest.len() < smoke_count * 17 {
            return None;
        }
        let mut smokes = Vec::with_capacity(smoke_count);
        for _ in 0..smoke_count {
            let agent = rest.get_u8();
            let position = [rest.get_i32_le(), rest.get_i32_le(), rest.get_i32_le()];
            let form = rest.get_u32_le();
            smokes.push(DuelSmoke { agent, position, form });
        }

        Some(DuelState {
            phase,
            round,
            deadline,
            slot,
            attacker: attacker != 0,
            peek,
            enemy_pulse,
            score,
            result: DuelResult {
                round: res_round,
                setup: res_setup,
                winner: res_winner,
                damage: res_damage,
                reaction: res_reaction,
                duration: res_duration,
                reason,
                scene: res_scene,
                shots: res_shots,
                map: res_map,
                map_generation: res_map_generation,
            },
            paused: paused != 0,
            votes,
            flags,
            map_generation,
            load_id,
            scene_limit,
            death_tick,
            next_freeze,
            round_clock,
            map,
            loading_map,
            weapon,
            flag_failures,
            any_loadout: any_loadout != 0,
            other_weapon,
            death_region,
            death_damage,
            death_from,
            smokes,
            blind_from,
            blind_until,
        })
    } else {
        None
    };

    if !rest.is_empty()
        || (flags & 4 != 0 && duel.is_none())
        || (round_clock != 0 && duel.as_ref().is_none_or(|d| d.round == 0))
    {
        return None;
    }

    Some((
        Snapshot {
            tick,
            players,
            duel,
            generation,
            arena_waiting: flags & 1 != 0,
            map_doors,
        },
        events,
    ))
}
