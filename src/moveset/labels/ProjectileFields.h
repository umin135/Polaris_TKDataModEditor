#pragma once
// ─────────────────────────────────────────────────────────────────────────────
//  ProjectileFields.h
//  Working names, display format and tooltips for tk_projectile (stride 0xE0):
//    u1[36] at +0x00, hit_condition +0x90, cancel +0x98, u2[16] at +0xA0.
//  Source: t8_projectile_fields.md (2026-12-10): IDA on the battle core (spawn branch
//  sub_141915300, per-frame update sub_141916E20, initial velocity sub_14190F0F0, end event
//  sub_141904D20, called with a trigger number) + 91 projectiles from 9 extracted movesets.
//  Reaction blocks confirmed in game: a block with value <= 0 sends nothing (TK8_AKUMA's
//  fireballs had 0 everywhere, so the missile BP's onHit / OnGuarded / OnExpired never ran).
//  IDA follow-up (2026-12-10): hit test sub_141970B30 (shape / size), projectile clash
//  sub_141970DB0 + sub_141878ED0 (sides, clash, immunity id), guard branch sub_1418927C0,
//  hit level getter sub_14190EB00, initial velocity sub_14190F0F0 (u1[7] / u1[8] axes).
//  Confidence tags in the tooltips:
//    [code]       read site and use confirmed in code
//    [code+data]  read in code, meaning inferred from data
//    [data]       inferred from data only
//  Every u1/u2 slot not listed here was 0 in all observed data; the editor shows those as
//  raw hex under "Other fields".
// ─────────────────────────────────────────────────────────────────────────────
#include <cstdint>

namespace ProjectileFields {

enum class Arr  : uint8_t { U1, U2 };
enum class Kind : uint8_t { Int, Hex };
enum class Group : uint8_t { Main, Reaction, Unknown };

struct Field {
    Arr         arr;
    uint8_t     idx;
    const char* name;
    Kind        kind;
    Group       group;
    const char* tip;
};

static constexpr Field kFields[] = {
    // ── main ────────────────────────────────────────────────────────────────
    { Arr::U1,  0, "type",            Kind::Int, Group::Main,
      "[code] Projectile type.\n"
      "2081: missile request (event 47) - spawns MissileInfo / character DA entry [effect_id].\n"
      "62 / 2086: events 117 / 118 (id = type).  Other values: events 112 / 113 (id = type).\n"
      "0 / 1008 / 2001 / 2080 / 2081 also send the per-frame update event (48).\n"
      "TK7 projectiles (type 62) never spawn a missile in TK8: use 2081." },
    { Arr::U1,  2, "effect_id",       Kind::Int, Group::Main,
      "[code] Effect Id sent with the missile request when type = 2081.\n"
      "Matches MissileInfo.EffectId or a key of the character effect DA\n"
      "(Azazel 30, True Devil Kazuya 40, Soldier / Anna 10)." },
    { Arr::U1,  6, "start_delay",     Kind::Int, Group::Main,
      "[code] Counted down every frame (as float). The projectile does not move while > 0.\n"
      "Observed: 0 / 1" },
    { Arr::U1,  7, "init_velocity_h", Kind::Int, Group::Main,
      "[code] Horizontal (forward) component of the initial velocity, rotated to the character's facing\n"
      "(sub_14190F0F0). Anna rocket 300, common 160 / 50" },
    { Arr::U1,  8, "init_velocity_v", Kind::Int, Group::Main,
      "[code] Vertical (Y) component of the initial velocity: the axis gravity reduces.\n"
      "Azazel pillar 250, Anna P22 -250" },
    { Arr::U2,  7, "gravity",         Kind::Int, Group::Main,
      "[code] Applied every frame: vel.y -= dt * gravity / 3600. Common records use 9800." },
    { Arr::U1, 10, "lifetime",        Kind::Int, Group::Main,
      "[code] Counted down every frame (as float). At 0 the projectile ends with trigger 6,\n"
      "which has no reaction block: it disappears without an event / effect.\n"
      "216000 or more never counts down (infinite). Observed: 100, 50, 10, 1" },
    { Arr::U1,  9, "hit_count",       Kind::Int, Group::Main,
      "[code] Copied to the remaining-hit counter; the projectile ends when it reaches 0\n"
      "(trigger 7, no reaction block: no event). Observed: 1, 16 (True Devil Kazuya multi-hit)" },
    { Arr::U1, 11, "hitbox_shape",    Kind::Int, Group::Main,
      "[code] Hitbox shape (sub_141970B30): 0 sphere (radius = size_1), 1 capsule (size_1, size_2),\n"
      "2 box (size_1..3, rotated with the facing). Projectile clashes use the same shape\n"
      "with clash_size_1..3. Observed: 0 / 1 / 2" },
    { Arr::U1, 12, "hitbox_size_1",   Kind::Int, Group::Main,
      "[code] Sphere radius / capsule and box dimension. Observed: 100 / 150 / 500 / 600, TDK 10000" },
    { Arr::U1, 13, "hitbox_size_2",   Kind::Int, Group::Main,
      "[code] Capsule / box dimension (unused by spheres). Observed: 0 / 100 / 150 / 250 / 370, TDK 10000" },
    { Arr::U1, 14, "hitbox_size_3",   Kind::Int, Group::Main,
      "[code] Third box dimension (shape 2 only). Only two Azazel records use 200." },
    { Arr::U1, 15, "hit_level",       Kind::Hex, Group::Main,
      "[code] Hit level (sub_14190EB00). Its low bits are tested against the defender's guard bits\n"
      "(high / mid / low); when it matches the defender's state mask the hit goes down the guard\n"
      "path (trigger 3). 0x10F / 0x41F / 0x907 / 0xB07 get special handling.\n"
      "Observed: 0x217, 0x31F, 0x707, 0x806, 0x512, 0x41F (TK7: one slot earlier)." },
    { Arr::U1, 19, "hit_state_value", Kind::Int, Group::Main,
      "[code] Non-zero: on hit the defender gets state 6 with this value (+4156 / +4160).\n"
      "Always 0 in observed data." },
    { Arr::U1, 18, "flag_48",         Kind::Int, Group::Main,
      "[code+data] Tested as != 0 by the update function. Always 0 in observed data." },

    // ── reaction blocks {kind, unused, value}, picked by the trigger passed to the end event
    //    function sub_141904D20(proj, owner, trigger). A block sends a battle event only when
    //    value > 0. kind -> event: 15 -> 49 (value passed), 1/6/7/11 -> 50, 12 -> 51,
    //    anything else -> 49 with value 0. Events 49/50/51 are probably Hit/Guard/Expired
    //    (dispatcher order: Request 47, Update 48, Hit, Guard, Expired, Clash, Cancel).
    { Arr::U1, 20, "spawn_reaction.kind",  Kind::Int, Group::Reaction,
      "[code] Trigger 1: right after spawn (projectile init sub_141915630).\n"
      "Picks the missile event: 15 -> 49, 1/6/7/11 -> 50, 12 -> 51, other -> 49 (value 0).\n"
      "Anna: kind 15, value 5005" },
    { Arr::U1, 21, "spawn_reaction.unused", Kind::Int, Group::Reaction, "[code] Not read (padding / unused)." },
    { Arr::U1, 22, "spawn_reaction.value", Kind::Int, Group::Reaction,
      "[code] Must be > 0 or the block sends nothing. Passed as event field [6].\n"
      "Probably an extra id for the event (sound / common effect?); 1 is enough for the BP effect." },
    { Arr::U1, 23, "reaction_unk.kind",    Kind::Int, Group::Reaction, "[data] No observed values (0). Use unknown." },
    { Arr::U1, 24, "reaction_unk.unused",  Kind::Int, Group::Reaction, "[data] No observed values (0). Use unknown." },
    { Arr::U1, 25, "reaction_unk.value",   Kind::Int, Group::Reaction, "[data] No observed values (0). Use unknown." },
    { Arr::U1, 26, "hit_reaction.kind",    Kind::Int, Group::Reaction,
      "[code] Trigger 2 (end of hit handling sub_1418927C0, probably a clean hit),\n"
      "trigger 4 (collided with something) and trigger 5 (below floor height).\n"
      "Picks the missile event: 15 -> 49, 1/6/7/11 -> 50, 12 -> 51, other -> 49 (value 0).\n"
      "Common P1-P4: kind 7, value 16. Anna: kind 15, value 5006" },
    { Arr::U1, 27, "hit_reaction.unused",  Kind::Int, Group::Reaction, "[code] Not read (padding / unused)." },
    { Arr::U1, 28, "hit_reaction.value",   Kind::Int, Group::Reaction,
      "[code] Must be > 0 or the block sends nothing. Passed as event field [6]." },
    { Arr::U1, 29, "guard_reaction.kind",  Kind::Int, Group::Reaction,
      "[code] Trigger 3: opponent state & projectile mask (+60) match in sub_1418927C0\n"
      "(probably guarded); also sub_141878ED0. No observed values.\n"
      "Picks the missile event: 15 -> 49, 1/6/7/11 -> 50, 12 -> 51, other -> 49 (value 0)." },
    { Arr::U1, 30, "guard_reaction.unused", Kind::Int, Group::Reaction, "[code] Not read (padding / unused)." },
    { Arr::U1, 31, "guard_reaction.value", Kind::Int, Group::Reaction,
      "[code] Must be > 0 or the block sends nothing. Passed as event field [6]." },
    { Arr::U1, 32, "reaction_8.kind",      Kind::Int, Group::Reaction,
      "[code] Trigger 8 (sub_14190BCA0, not identified yet). No observed values.\n"
      "Picks the missile event: 15 -> 49, 1/6/7/11 -> 50, 12 -> 51, other -> 49 (value 0)." },
    { Arr::U1, 33, "reaction_8.unused",    Kind::Int, Group::Reaction, "[code] Not read (padding / unused)." },
    { Arr::U1, 34, "reaction_8.value",     Kind::Int, Group::Reaction,
      "[code] Must be > 0 or the block sends nothing. Passed as event field [6]." },

    // ── named but unknown ───────────────────────────────────────────────────
    { Arr::U2,  0, "hits_same_side",   Kind::Int, Group::Main,
      "[code] Non-zero: can hit characters on the owner's own side (sub_141878ED0). Always 0." },
    { Arr::U2,  1, "hits_opponent",    Kind::Int, Group::Main,
      "[code] Non-zero: can hit characters on the other side. Always 1." },
    { Arr::U2,  2, "can_clash",        Kind::Int, Group::Main,
      "[code] Two projectiles clash only when both have it set: each loses a hit (trigger 7 at 0).\n"
      "[data] 1 (0 only on Anna's type 2081 records)." },
    { Arr::U2,  3, "clash_size_1",     Kind::Int, Group::Main,
      "[code] Clash shape size (shape from hitbox_shape; sub_141970DB0).\n"
      "[data] 300 on type 2081 records only (TK7: one slot earlier)." },
    { Arr::U2,  4, "clash_size_2",     Kind::Int, Group::Main, "[code] Clash shape size 2. Always 0." },
    { Arr::U2,  5, "clash_size_3",     Kind::Int, Group::Main, "[code] Clash shape size 3. Always 0." },
    { Arr::U2,  6, "immunity_id",      Kind::Int, Group::Main,
      "[code] Skipped when the defender's projectile-immunity list (+1824) holds this id.\n"
      "[data] 0-4 (2081: Anna 3/2, Azazel 4, others 1)." },
    { Arr::U2, 11, "guard_flag_CC",    Kind::Int, Group::Unknown,
      "[code] > 0 sets flag 0x40 in the guard result (sub_1418927C0). Exact effect unknown.\n"
      "[data] Observed: 0 / 1 / 10 / 20 / 30 / 40" },
};

// Named entry for a slot, or nullptr.
inline const Field* Find(Arr arr, int idx)
{
    for (const Field& f : kFields)
        if (f.arr == arr && f.idx == idx) return &f;
    return nullptr;
}

// One-line meaning of a type value (shown under the field).
inline const char* TypeHint(uint32_t type)
{
    switch (type) {
        case 2081: return "missile request: spawns effect_id";
        case 62:   return "event 117 (no missile in TK8)";
        case 2086: return "event 118";
        case 0:    return "-";
        default:   return "event 112 / 113 (id = type)";
    }
}

// One-line meaning of a reaction block's kind (the missile event it raises).
inline const char* ReactionKindHint(uint32_t kind)
{
    switch (kind) {
        case 0:  return nullptr;
        case 15: return "missile event 49 (Hit?), value passed";
        case 1: case 6: case 7: case 11: return "missile event 50 (Guard?)";
        case 12: return "missile event 51 (Expired?)";
        default: return "missile event 49 (Hit?), value sent as 0";
    }
}

// Warning under a reaction block's value: a block with a kind set but value <= 0 sends nothing.
inline const char* ReactionValueHint(uint32_t kind, uint32_t value)
{
    if (kind != 0 && (int32_t)value <= 0) return "value <= 0: this block sends no event";
    return nullptr;
}

static constexpr uint32_t kLifetimeInfinite = 216000;

} // namespace ProjectileFields
