#include "MvlData.h"

#include <cstring>
#include <cstdio>
#include <algorithm>
#include <windows.h>

namespace Mvl {

// -------------------------------------------------------------
//  Little-endian helpers
// -------------------------------------------------------------
static uint32_t RdU32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t RdU16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
static void     WrU32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
static void     WrU16(uint8_t* p, uint16_t v) { memcpy(p, &v, 2); }

uint32_t Displayable::U32(size_t off) const      { return RdU32(raw + off); }
void     Displayable::SetU32(size_t off, uint32_t v) { WrU32(raw + off, v); }
uint16_t Displayable::U16(size_t off) const      { return RdU16(raw + off); }
void     Displayable::SetU16(size_t off, uint16_t v) { WrU16(raw + off, v); }
uint16_t Playable::U16(size_t off) const         { return RdU16(raw + off); }
void     Playable::SetU16(size_t off, uint16_t v)    { WrU16(raw + off, v); }
uint32_t Playable::U32(size_t off) const         { return RdU32(raw + off); }
void     Playable::SetU32(size_t off, uint32_t v)    { WrU32(raw + off, v); }

const char* KindName(uint16_t kind)
{
    switch (kind)
    {
    case 0x00: return "move";                       // Move List (rows before the combo samples)
    case 0x08: return "category";                   // heading row of the section that follows
    case 0x0A: return "combo sample";               // Combos tab (TEXT_000_MOVELIST_SAMPLE_*)
    case 0x0E: return "per-character table";        // int16 per character id at +0x4C
    case 0x0F: return "indexed list (0xF)";         // looked up by index
    case 0x10: return "key moves (MAIN)";           // list mode 2 (MOVELIST_MAIN_* keys)
    case 0x11: return "assist key data";            // JP name "assist key data", no text keys
    case 0x12: return "practice list A (0x12)";     // TEXT_000_UI_PRACTICE_* keys
    case 0x13: return "practice list B (0x13)";     // TEXT_000_UI_PRACTICE_* keys
    case 0x14: return "special style list";         // list mode 3 (SPLIST_* commands)
    case 0x15: return "throws (0x15)";              // first row looked up directly
    default:   return nullptr;
    }
}

std::string InputLabel(const Input& in)
{
    static const char* kDir[4] = { "U", "F", "D", "B" };
    static const char* kBtn[4] = { "2", "4", "3", "1" };   // bit 0x10 << i
    std::string s;
    for (int i = 0; i < 4; ++i)
        if (in.directions & (0x10 << i)) { if (!s.empty()) s += "/"; s += kDir[i]; }
    // Buttons in 1,2,3,4 order
    static const int kOrder[4] = { 3, 0, 2, 1 };
    for (int k = 0; k < 4; ++k)
    {
        const int i = kOrder[k];
        if (in.buttons & (0x10 << i)) { if (!s.empty()) s += "+"; s += kBtn[i]; }
    }
    if (s.empty()) s = ((in.directions | in.buttons) & 0x0F) ? "?" : "N";
    else if ((in.directions | in.buttons) & 0x0F) s += " ?";
    return s;
}

// -------------------------------------------------------------
//  Load
// -------------------------------------------------------------
static int ClampI(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

bool File::Load(const std::string& path)
{
    *this = File();
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) { error = "Cannot open the file."; return false; }
    std::vector<uint8_t> d;
    uint8_t buf[65536];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) d.insert(d.end(), buf, buf + got);
    fclose(f);
    return LoadBytes(d);
}

bool File::LoadBytes(const std::vector<uint8_t>& d)
{
    *this = File();
    auto fail = [&](const char* m) { error = m; loaded = false; return false; };

    if (d.size() < 0x20 || memcmp(d.data(), "MVLT", 4) != 0) return fail("Not an MVLT file.");
    const uint32_t nd   = RdU32(&d[0x08]);
    const uint32_t np   = RdU32(&d[0x0C]);
    const uint32_t base = RdU32(&d[0x10]);
    const uint32_t od   = RdU32(&d[0x14]);
    const uint32_t op   = RdU32(&d[0x18]);
    const uint32_t oi   = RdU32(&d[0x1C]);
    if (base != 0x20 && base != 0x28) return fail("Unknown header size.");
    m_hasSec5Ptr = (base >= 0x28);
    const uint32_t o5 = m_hasSec5Ptr ? RdU32(&d[0x20]) : 0;
    const uint32_t o6 = m_hasSec5Ptr ? RdU32(&d[0x24]) : 0;
    const size_t   n  = d.size();

    if (od < base || od > n || op < od || oi < op || oi > n) return fail("Bad section offsets.");
    if ((size_t)od + (size_t)nd * kDisplayableSize != op) return fail("Displayable block size mismatch.");
    if ((size_t)op + (size_t)np * kPlayableSize != oi)    return fail("Playable block size mismatch.");

    // Inputs run to section 5 (or 6, or EOF)
    size_t inEnd = o5 ? o5 : (o6 ? o6 : n);
    if (inEnd < oi || inEnd > n || (inEnd - oi) % kInputSize) return fail("Input block size mismatch.");
    if (o5 && (o5 > n || (o6 ? o6 : n) < o5 || (((o6 ? o6 : n) - o5) % kSec5Size))) return fail("Section 5 size mismatch.");
    if (o6 && (o6 > n || (n - o6) % kSec6Size)) return fail("Section 6 size mismatch.");
    if (!o5 && !o6 && inEnd != n) return fail("Trailing data after inputs.");

    m_header.assign(d.begin(), d.begin() + base);
    m_pool.assign(d.begin() + base, d.begin() + od);

    displayables.resize(nd);
    for (uint32_t i = 0; i < nd; ++i) memcpy(displayables[i].raw, &d[od + i * kDisplayableSize], kDisplayableSize);
    playables.resize(np);
    for (uint32_t i = 0; i < np; ++i) memcpy(playables[i].raw, &d[op + i * kPlayableSize], kPlayableSize);
    const size_t ni = (inEnd - oi) / kInputSize;
    inputs.resize(ni);
    for (size_t i = 0; i < ni; ++i)
    {
        const uint8_t* p = &d[oi + i * kInputSize];
        inputs[i] = { p[0], p[1], p[2], p[3] };
    }
    if (o5) sec5.assign(d.begin() + o5, d.begin() + (o6 ? o6 : n));
    if (o6) sec6.assign(d.begin() + o6, d.end());

    IndexStrings();
    loaded = true;
    return true;
}

void File::IndexStrings()
{
    m_strIndex.clear();
    for (const auto& e : displayables)
        for (int s = 0; s < kTextSlots; ++s)
        {
            const uint32_t off = e.TextOff(s);
            if (off == kNoString || off >= m_pool.size()) continue;
            m_strIndex.emplace(Text(off), off);   // first offset wins
        }
}

std::string File::Text(uint32_t off) const
{
    if (off == kNoString || off >= m_pool.size()) return {};
    const char* p   = (const char*)m_pool.data() + off;
    const size_t mx = m_pool.size() - off;
    return std::string(p, strnlen(p, mx));
}

uint32_t File::InternString(const std::string& s)
{
    auto it = m_strIndex.find(s);
    if (it != m_strIndex.end()) return it->second;
    const uint32_t off = (uint32_t)m_pool.size();
    m_pool.insert(m_pool.end(), s.begin(), s.end());
    m_pool.push_back(0);
    m_pool.push_back(0);
    m_strIndex.emplace(s, off);
    return off;
}

// -------------------------------------------------------------
//  Build / Save
// -------------------------------------------------------------
std::vector<uint8_t> File::Build() const
{
    std::vector<uint8_t> out(m_header);
    out.insert(out.end(), m_pool.begin(), m_pool.end());
    while (out.size() % 4) out.push_back(0);

    const uint32_t od = (uint32_t)out.size();
    for (const auto& e : displayables) out.insert(out.end(), e.raw, e.raw + kDisplayableSize);
    const uint32_t op = (uint32_t)out.size();
    for (const auto& p : playables) out.insert(out.end(), p.raw, p.raw + kPlayableSize);
    const uint32_t oi = (uint32_t)out.size();
    for (const auto& in : inputs)
    {
        out.push_back(in.directions); out.push_back(in.buttons);
        out.push_back(in.frames);     out.push_back(in.highlight);
    }
    const uint32_t o5 = sec5.empty() ? 0 : (uint32_t)out.size();
    out.insert(out.end(), sec5.begin(), sec5.end());
    const uint32_t o6 = sec6.empty() ? 0 : (uint32_t)out.size();
    out.insert(out.end(), sec6.begin(), sec6.end());

    WrU32(&out[0x08], (uint32_t)displayables.size());
    WrU32(&out[0x0C], (uint32_t)playables.size());
    WrU32(&out[0x14], od);
    WrU32(&out[0x18], op);
    WrU32(&out[0x1C], oi);
    if (m_hasSec5Ptr) { WrU32(&out[0x20], o5); WrU32(&out[0x24], o6); }
    return out;
}

bool File::Save(const std::string& path, std::string& err) const
{
    const std::vector<uint8_t> bytes = Build();
    const std::string tmp = path + ".tmp";
    FILE* f = nullptr;
    if (fopen_s(&f, tmp.c_str(), "wb") != 0 || !f) { err = "Cannot write " + tmp; return false; }
    const bool ok = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    if (fclose(f) != 0 || !ok) { DeleteFileA(tmp.c_str()); err = "Write failed."; return false; }
    if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        DeleteFileA(tmp.c_str());
        err = "Cannot replace " + path;
        return false;
    }
    return true;
}

// -------------------------------------------------------------
//  Structural edits
// -------------------------------------------------------------
void File::InsertDisplayable(int at, const Displayable& d)
{
    at = ClampI(at, 0, (int)displayables.size());
    displayables.insert(displayables.begin() + at, d);
}

void File::RemoveDisplayable(int at)
{
    if (at < 0 || at >= (int)displayables.size()) return;
    displayables.erase(displayables.begin() + at);
}

int File::PlayableRefCount(int pid) const
{
    int n = 0;
    for (const auto& e : displayables)
    {
        const int s = e.PlayableId(), c = e.PlayableCount() > 0 ? e.PlayableCount() : 1;
        if (s >= 0 && pid >= s && pid < s + c) ++n;
    }
    return n;
}

int File::AddPlayableCopy(int src, int count)
{
    if (count < 1) count = 1;
    if (src < 0 || src + count > (int)playables.size()) return -1;
    const int first = (int)playables.size();
    for (int k = 0; k < count; ++k)
    {
        Playable p = playables[src + k];
        const uint32_t start = p.InputStart(), cnt = p.InputCount();
        const uint32_t newStart = (uint32_t)inputs.size();
        for (uint32_t i = 0; i < cnt && start + i < newStart; ++i)
            inputs.push_back(inputs[start + i]);
        p.SetInputStart(newStart);
        p.SetInputCount((uint16_t)((uint32_t)inputs.size() - newStart));
        playables.push_back(p);
    }
    return first;
}

// Vanilla sequences never overlap (checked on all 42 files), but a hand-made file might share
// inputs between playables: give the edited one its own copy at the end first, so an edit never
// changes another demo.
void File::DetachInputs(int playable)
{
    Playable& p = playables[playable];
    const uint32_t s = p.InputStart(), c = p.InputCount();
    if (c == 0) return;
    bool shared = false;
    for (int i = 0; i < (int)playables.size() && !shared; ++i)
    {
        if (i == playable) continue;
        const uint32_t qs = playables[i].InputStart(), qc = playables[i].InputCount();
        shared = qc && qs < s + c && s < qs + qc;
    }
    if (!shared) return;
    const uint32_t ns = (uint32_t)inputs.size();
    for (uint32_t k = 0; k < c && s + k < ns; ++k) inputs.push_back(inputs[s + k]);
    p.SetInputStart(ns);
}

int File::AddBlankPlayable()
{
    Playable p;
    p.SetU16(0x02, 1800);                       // distance: 1800 in most vanilla demos
    p.SetInputStart((uint32_t)inputs.size());
    p.SetInputCount(0);
    playables.push_back(p);
    return (int)playables.size() - 1;
}

void File::InsertInput(int playable, int pos, const Input& in)
{
    if (playable < 0 || playable >= (int)playables.size()) return;
    DetachInputs(playable);
    Playable& p = playables[playable];
    if (p.InputCount() >= 0xFFFF) return;
    pos = ClampI(pos, 0, (int)p.InputCount());
    const uint32_t at = p.InputStart() + (uint32_t)pos;
    if (at > inputs.size()) return;
    inputs.insert(inputs.begin() + at, in);
    // Sequences no longer overlap: every other one starting at or after the insertion point moves.
    for (int i = 0; i < (int)playables.size(); ++i)
    {
        if (i == playable) continue;
        Playable& q = playables[i];
        if (q.InputStart() >= at) q.SetInputStart(q.InputStart() + 1);
    }
    p.SetInputCount((uint16_t)(p.InputCount() + 1));
}

void File::RemoveInput(int playable, int pos)
{
    if (playable < 0 || playable >= (int)playables.size()) return;
    DetachInputs(playable);
    Playable& p = playables[playable];
    if (pos < 0 || pos >= (int)p.InputCount()) return;
    const uint32_t at = p.InputStart() + (uint32_t)pos;
    if (at >= inputs.size()) return;
    inputs.erase(inputs.begin() + at);
    for (int i = 0; i < (int)playables.size(); ++i)
    {
        if (i == playable) continue;
        Playable& q = playables[i];
        if (q.InputStart() > at) q.SetInputStart(q.InputStart() - 1);
    }
    p.SetInputCount((uint16_t)(p.InputCount() - 1));
}

} // namespace Mvl
