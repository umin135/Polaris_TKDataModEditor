#pragma once
// -------------------------------------------------------------
//  .mvl (MVLT) -- the in-game command list (Practice > Move List) of a moveset.
//  Layout (all little-endian, sections contiguous, no padding between them):
//
//    0x00  "MVLT"
//    0x04  u16 5, u16 6 (u16 2 in the one-entry placeholder dek.mvl)
//    0x08  u32 displayable count
//    0x0C  u32 playable count
//    0x10  u32 string-pool start  (= header size: 0x28, or 0x20 for the short header)
//    0x14  u32 displayables offset (372 bytes each)
//    0x18  u32 playables offset    (24 bytes each)
//    0x1C  u32 inputs offset       (4 bytes each)
//    0x20  u32 section-5 offset    (16 bytes each; 0 = absent)        -- long header only
//    0x24  u32 section-6 offset    (16 bytes each, to EOF; 0 = absent) -- long header only
//    [pool] strings, each followed by two NULs; displayable text slots hold offsets from
//           the pool start. Slots 0..11 are GTB text keys (TEXT_000_MOVELIST_...), 13/14 are
//           the developers' Japanese text. 0xFFFFFFFF = no string.
//
//  Strings: the original pool is kept byte for byte (so an unedited file is written back
//  identical) and new strings are appended after it; strings no longer referenced are left
//  in place (harmless, the game only follows offsets).
//  Unknown fields / sections are kept raw.
// -------------------------------------------------------------
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>

namespace Mvl {

constexpr uint32_t kNoString        = 0xFFFFFFFFu;
constexpr int      kTextSlots       = 16;
constexpr size_t   kDisplayableSize = 372;
constexpr size_t   kPlayableSize    = 24;
constexpr size_t   kInputSize       = 4;
constexpr size_t   kSec5Size        = 16;
constexpr size_t   kSec6Size        = 16;

// Displayable byte offsets (IDA, TEKKEN 8 3.03: movelist manager sub_141901F00 and the
// lookups around sub_141906C00..sub_141908080, demo player sub_14190D900 / sub_14190FAD0)
constexpr size_t kDispPlayableId    = 0x44;  // int16: first demo (playable); -1 = none
constexpr size_t kDispPlayableCount = 0x46;  // int16: demos used (consecutive from 0x44); one is
                                             // picked at random when kDispDemoMode is 2 or 4
constexpr size_t kDispKind          = 0x48;  // uint16: row kind = which list it belongs to
constexpr size_t kDispDemoMode      = 0x4A;  // uint16: 2/4 random demo, 3/4 checked by the demo loop
constexpr size_t kDispCharTable     = 0x4C;  // kind 0xE: int16[128] indexed by character id
                                             // (90 / 91 = special forms); other kinds: 0xFF fill
constexpr size_t kDispFlags         = 0x14C; // 12 bytes, see the Editor's field list
constexpr size_t kDispDamage        = 0x151; // uint8: damage shown for combo samples
constexpr size_t kDispGroupKey      = 0x152; // uint8: key the per-kind lookups search for
constexpr size_t kDispFlag155       = 0x155; // uint8: read by sub_1419104D0
constexpr size_t kDispFilterBlock   = 0x156; // uint8: non-zero hides the row from icon filters

// Playable byte offsets
constexpr size_t kPlayInputCount = 0x0E;   // uint16
constexpr size_t kPlayInputStart = 0x10;   // uint32: input index in the file (a pointer offset
                                           // once the game has loaded it)
constexpr size_t kPlayFlags17    = 0x17;   // uint8: bit 0 = 60-frame lead-in instead of 30

struct Displayable {
    uint8_t raw[kDisplayableSize] = {};

    uint32_t U32(size_t off) const;
    void     SetU32(size_t off, uint32_t v);
    uint16_t U16(size_t off) const;
    void     SetU16(size_t off, uint16_t v);

    uint32_t TextOff(int slot) const        { return U32((size_t)slot * 4); }
    void     SetTextOff(int slot, uint32_t v) { SetU32((size_t)slot * 4, v); }
    int16_t  PlayableId() const             { return (int16_t)U16(kDispPlayableId); }
    void     SetPlayableId(int16_t v)       { SetU16(kDispPlayableId, (uint16_t)v); }
    int      PlayableCount() const          { return (int16_t)U16(kDispPlayableCount); }
    void     SetPlayableCount(int v)        { SetU16(kDispPlayableCount, (uint16_t)v); }
    uint16_t Kind() const                   { return U16(kDispKind); }
    bool     IsCategory() const             { return Kind() == 8; }
    bool     HasCharTable() const           { return Kind() == 0xE; }
};

// Row kinds (+0x48). The game finds each list by scanning for its kind; category rows (8)
// just before a section belong to it.
const char* KindName(uint16_t kind);       // nullptr for unknown kinds

struct Playable {
    uint8_t raw[kPlayableSize] = {};

    uint16_t U16(size_t off) const;
    void     SetU16(size_t off, uint16_t v);
    uint32_t U32(size_t off) const;
    void     SetU32(size_t off, uint32_t v);

    uint16_t InputCount() const        { return U16(kPlayInputCount); }
    void     SetInputCount(uint16_t v) { SetU16(kPlayInputCount, v); }
    uint32_t InputStart() const        { return U32(kPlayInputStart); }
    void     SetInputStart(uint32_t v) { SetU32(kPlayInputStart, v); }
};

// Demo input: directions (0x10 U, 0x20 F, 0x40 D, 0x80 B), buttons (0x10 2, 0x20 4,
// 0x40 3, 0x80 1), frames held, highlight (0/1/2). Bit meanings from TKMovesets2 (T7).
struct Input {
    uint8_t directions = 0;
    uint8_t buttons    = 0;
    uint8_t frames     = 1;
    uint8_t highlight  = 0;
};
std::string InputLabel(const Input& in);   // "D/F+1+2", "N" for neutral

class File {
public:
    bool        loaded = false;
    std::string error;

    std::vector<Displayable> displayables;
    std::vector<Playable>    playables;
    std::vector<Input>       inputs;
    std::vector<uint8_t>     sec5;   // raw, kept as is
    std::vector<uint8_t>     sec6;   // raw, kept as is

    bool Load(const std::string& path);                             // ANSI path, like the other moveset files
    bool LoadBytes(const std::vector<uint8_t>& d);
    std::vector<uint8_t> Build() const;
    bool Save(const std::string& path, std::string& err) const;     // tmp + replace

    // Strings
    std::string Text(uint32_t off) const;            // "" for kNoString / out of range
    uint32_t    InternString(const std::string& s);  // existing offset or appended

    // Structural edits. Displayables: nothing else refers to their index.
    // Playables: displayables' playable_id are shifted. Inputs: playables' starts / counts.
    void InsertDisplayable(int at, const Displayable& d);
    void RemoveDisplayable(int at);
    int  AddPlayableCopy(int src, int count = 1);     // copies [src, src+count) + their inputs to the end; returns first new id
    int  AddBlankPlayable();                          // no inputs, distance 1800; returns new id
    int  PlayableRefCount(int pid) const;             // entries whose demo range covers pid
    void InsertInput(int playable, int pos, const Input& in);   // pos within the playable's sequence
    void RemoveInput(int playable, int pos);

private:
    std::vector<uint8_t> m_header;       // [0, pool start), counts / offsets patched on build
    std::vector<uint8_t> m_pool;         // original pool + appended strings
    bool                 m_hasSec5Ptr = false;  // long header (0x20/0x24 fields exist)
    std::unordered_map<std::string, uint32_t> m_strIndex;   // string -> first offset
    void IndexStrings();
    void DetachInputs(int playable);
};

} // namespace Mvl
