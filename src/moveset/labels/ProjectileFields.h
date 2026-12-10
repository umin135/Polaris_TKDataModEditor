#pragma once
// ─────────────────────────────────────────────────────────────────────────────
//  ProjectileFields.h
//  Working names, display format and tooltips for tk_projectile (stride 0xE0):
//    u1[36] at +0x00, hit_condition +0x90, cancel +0x98, u2[16] at +0xA0.
//  Source: t8_projectile_fields.md (2026-12-10): IDA on the battle core (spawn branch
//  sub_141915300, per-frame update sub_141916E20, initial velocity sub_14190F0F0, end event
//  sub_141904D20) + 91 projectiles from 9 extracted movesets.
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
      "[code+data] Component of the initial velocity vector, rotated to the character's facing.\n"
      "Anna rocket 300, common 160 / 50. (Which of h / v is horizontal is still unconfirmed.)" },
    { Arr::U1,  8, "init_velocity_v", Kind::Int, Group::Main,
      "[code+data] Other component of the initial velocity vector.\n"
      "Azazel pillar 250, Anna P22 -250" },
    { Arr::U2,  7, "gravity",         Kind::Int, Group::Main,
      "[code] Applied every frame: vel.y -= dt * gravity / 3600. Common records use 9800." },
    { Arr::U1, 10, "lifetime",        Kind::Int, Group::Main,
      "[code] Counted down every frame (as float). At 0 the projectile ends with end event 6 (expired).\n"
      "216000 or more never counts down (infinite). Observed: 100, 50, 10, 1" },
    { Arr::U1,  9, "hit_count",       Kind::Int, Group::Main,
      "[code] Copied to the remaining-hit counter; the projectile ends when it reaches 0.\n"
      "Observed: 1, 16 (True Devil Kazuya multi-hit)" },
    { Arr::U1, 12, "hitbox_size_a",   Kind::Int, Group::Main,
      "[data] Probably a hitbox size. Observed: 100 / 150 / 500 / 600, TDK 10000" },
    { Arr::U1, 13, "hitbox_size_b",   Kind::Int, Group::Main,
      "[data] Probably a hitbox size. Observed: 0 / 100 / 150 / 250 / 370, TDK 10000" },
    { Arr::U1, 15, "hit_param",       Kind::Hex, Group::Main,
      "[data] Observed: 0x217, 0x31F, 0x707, 0x806, 0x512, 0x41F.\n"
      "TK7 has the same values one slot earlier." },
    { Arr::U1, 18, "flag_48",         Kind::Int, Group::Main,
      "[code+data] Tested as != 0 by the update function. Always 0 in observed data." },

    // ── reactions: {kind, _, value} triples used by the end event function ──
    { Arr::U1, 20, "reaction_ev1.kind",   Kind::Int, Group::Reaction,
      "[code] Used on end event 1 (probably opponent hit).\n"
      "kind 15 -> missile event 49, 1/6/7/11 -> 50, 12 -> 51. Anna: kind 15, value 5005" },
    { Arr::U1, 21, "reaction_ev1._",      Kind::Int, Group::Reaction, "[code] Unused slot of the triple." },
    { Arr::U1, 22, "reaction_ev1.value",  Kind::Int, Group::Reaction,
      "[code] Passed as event field [6] (extra id: sound / common effect?)." },
    { Arr::U1, 23, "reaction_unk.kind",   Kind::Int, Group::Reaction, "[data] No observed values (0)." },
    { Arr::U1, 24, "reaction_unk._",      Kind::Int, Group::Reaction, "[data] No observed values (0)." },
    { Arr::U1, 25, "reaction_unk.value",  Kind::Int, Group::Reaction, "[data] No observed values (0)." },
    { Arr::U1, 26, "reaction_ev245.kind", Kind::Int, Group::Reaction,
      "[code] Used on end events 2, 4 (collision) and 5 (below floor).\n"
      "Common P1-P4: kind 7, value 16. Anna: kind 15, value 5006" },
    { Arr::U1, 27, "reaction_ev245._",    Kind::Int, Group::Reaction, "[code] Unused slot of the triple." },
    { Arr::U1, 28, "reaction_ev245.value",Kind::Int, Group::Reaction, "[code] Passed as event field [6]." },
    { Arr::U1, 29, "reaction_ev3.kind",   Kind::Int, Group::Reaction, "[code] Used on end event 3. No observed values." },
    { Arr::U1, 30, "reaction_ev3._",      Kind::Int, Group::Reaction, "[code] Unused slot of the triple." },
    { Arr::U1, 31, "reaction_ev3.value",  Kind::Int, Group::Reaction, "[code] Passed as event field [6]." },
    { Arr::U1, 32, "reaction_ev8.kind",   Kind::Int, Group::Reaction, "[code] Used on end event 8. No observed values." },
    { Arr::U1, 33, "reaction_ev8._",      Kind::Int, Group::Reaction, "[code] Unused slot of the triple." },
    { Arr::U1, 34, "reaction_ev8.value",  Kind::Int, Group::Reaction, "[code] Passed as event field [6]." },

    // ── named but unknown ───────────────────────────────────────────────────
    { Arr::U1, 11, "unk_2C",           Kind::Int, Group::Unknown, "[data] Observed: 0 / 1 / 2" },
    { Arr::U1, 14, "unk_38",           Kind::Int, Group::Unknown, "[data] Only two Azazel records use 200." },
    { Arr::U2,  1, "unk_A4",           Kind::Int, Group::Unknown, "[data] Always 1." },
    { Arr::U2,  2, "unk_A8",           Kind::Int, Group::Unknown, "[data] 1 (0 only on Anna's type 2081 records)." },
    { Arr::U2,  3, "missile_param_AC", Kind::Int, Group::Unknown,
      "[data] 300 on type 2081 records only. (TK7 has it one slot earlier.)" },
    { Arr::U2,  6, "unk_B8",           Kind::Int, Group::Unknown,
      "[data] 0-4 (2081: Anna 3/2, Azazel 4, others 1)." },
    { Arr::U2, 11, "unk_CC",           Kind::Int, Group::Unknown, "[data] Observed: 0 / 1 / 10 / 20 / 30 / 40" },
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

// One-line meaning of a reaction kind (missile event it raises), or nullptr.
inline const char* ReactionKindHint(uint32_t kind)
{
    switch (kind) {
        case 15: return "missile event 49 (hit?)";
        case 1: case 6: case 7: case 11: return "missile event 50 (guard?)";
        case 12: return "missile event 51 (expired?)";
        default: return nullptr;
    }
}

static constexpr uint32_t kLifetimeInfinite = 216000;

} // namespace ProjectileFields
