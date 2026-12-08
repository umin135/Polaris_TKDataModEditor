// UePackageIndex.cpp -- .utoc directory-index reader (see header).
#include "moveset/data/UePackageIndex.h"
#include <windows.h>
#include <cstdio>
#include <cstring>

// ==========================================================
//  helpers
// ==========================================================
static uint64_t Fnv1a64(const std::string& s)
{
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    return h;
}

static std::string Lower(std::string s)
{
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

static std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// Mounted file path ("../../../Polaris/Content/a/B.uasset") -> index key ("polaris/content/a/b"),
// or "" for anything that is not a package (.uasset / .umap).
static std::string PackageKeyFromFile(const std::string& full)
{
    std::string p = Lower(full);
    size_t i = 0;
    while (p.compare(i, 3, "../") == 0) i += 3;
    while (i < p.size() && p[i] == '/') ++i;
    size_t n = p.size();
    if (n >= 7 && p.compare(n - 7, 7, ".uasset") == 0) n -= 7;
    else if (n >= 5 && p.compare(n - 5, 5, ".umap") == 0) n -= 5;
    else return {};
    return p.substr(i, n - i);
}

// "/Game/a/B.B" | "/Game/a/BP.BP_C" | "/Game/a/B" -> "polaris/content/a/b" ("" if unresolvable).
static std::string PackageKeyFromObjectPath(const std::string& path)
{
    std::string p = Lower(path);
    size_t a = 0;
    while (a < p.size() && (p[a] == ' ' || p[a] == '\t')) ++a;
    size_t b = p.size();
    while (b > a && (p[b - 1] == ' ' || p[b - 1] == '\t')) --b;
    p = p.substr(a, b - a);
    size_t slash = p.find_last_of('/');
    size_t dot   = p.find('.', slash == std::string::npos ? 0 : slash);
    if (dot != std::string::npos) p.resize(dot);
    if (p.compare(0, 6, "/game/") == 0)   return "polaris/content/" + p.substr(6);
    if (p.compare(0, 8, "/engine/") == 0) return "engine/content/" + p.substr(8);
    return {};
}

// FString at d[p] (int32 length, negative = UTF-16, includes the terminator).
static bool ReadFString(const std::vector<uint8_t>& d, size_t& p, std::string& out)
{
    if (p + 4 > d.size()) return false;
    int32_t n; memcpy(&n, &d[p], 4); p += 4;
    out.clear();
    if (n == 0) return true;
    if (n > 0) {
        if (p + (size_t)n > d.size()) return false;
        out.assign((const char*)&d[p], (size_t)n);
        p += (size_t)n;
    } else {
        size_t cnt = (size_t)(-(int64_t)n);
        if (cnt > (1u << 20) || p + cnt * 2 > d.size()) return false;
        std::wstring w(cnt, L'\0');
        memcpy(&w[0], &d[p], cnt * 2);
        p += cnt * 2;
        out = WideToUtf8(w);
    }
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return true;
}

template <class T> static bool Rd(const std::vector<uint8_t>& d, size_t& p, T& v)
{
    if (p + sizeof(T) > d.size()) return false;
    memcpy(&v, &d[p], sizeof(T)); p += sizeof(T);
    return true;
}

// Reads the package keys of one .utoc. Returns false if the file is not a readable container
// (bad magic, encrypted, no directory index, truncated).
static bool ReadUtocPackages(const std::wstring& path, std::vector<std::string>& keys)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    auto readAt = [&](uint64_t off, void* buf, DWORD len) -> bool {
        LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
        DWORD got = 0;
        return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && ReadFile(h, buf, len, &got, nullptr) && got == len;
    };

    // FIoStoreTocHeader (144 bytes)
    uint8_t hd[144];
    bool ok = readAt(0, hd, sizeof(hd)) && memcmp(hd, "-==--==--==--==-", 16) == 0;
    std::vector<uint8_t> dir;
    if (ok) {
        const uint8_t ver = hd[16];
        uint32_t f[9]; memcpy(f, hd + 20, sizeof(f));
        const uint32_t hsize = f[0], entries = f[1], cblocks = f[2], cbsize = f[3],
                       cmcount = f[4], cmlen = f[5], dirSize = f[7];
        const uint8_t  flags = hd[80];                 // Compressed 1 | Encrypted 2 | Signed 4 | Indexed 8
        uint32_t seeds = 0, noHash = 0;
        memcpy(&seeds, hd + 84, 4);
        memcpy(&noHash, hd + 96, 4);

        ok = ver >= 2 && (flags & 8) && !(flags & 2) && dirSize > 0 && dirSize < (256u << 20);
        if (ok) {
            uint64_t o = hsize;
            o += (uint64_t)entries * 12;               // chunk ids
            o += (uint64_t)entries * 10;               // offset/lengths
            if (ver >= 4) o += (uint64_t)seeds * 4;    // perfect-hash seeds
            if (ver >= 5) o += (uint64_t)noHash * 4;   // chunks without perfect hash
            o += (uint64_t)cblocks * cbsize;           // compression blocks
            o += (uint64_t)cmcount * cmlen;            // compression method names
            if (flags & 4) {                           // signatures
                int32_t hs = 0;
                ok = readAt(o, &hs, 4) && hs >= 0 && hs < 4096;
                o += 4 + (uint64_t)hs * 2 + (uint64_t)cblocks * 20;
            }
            if (ok) {
                dir.resize(dirSize);
                ok = readAt(o, dir.data(), dirSize);
            }
        }
    }
    CloseHandle(h);
    if (!ok) return false;

    // FIoDirectoryIndexResource
    size_t p = 0;
    std::string mount;
    int32_t nd = 0, nf = 0, ns = 0;
    if (!ReadFString(dir, p, mount) || !Rd(dir, p, nd) || nd <= 0 || p + (size_t)nd * 16 > dir.size()) return false;
    const size_t dirOff = p; p += (size_t)nd * 16;
    if (!Rd(dir, p, nf) || nf < 0 || p + (size_t)nf * 12 > dir.size()) return false;
    const size_t fileOff = p; p += (size_t)nf * 12;
    if (!Rd(dir, p, ns) || ns < 0) return false;
    std::vector<std::string> strs((size_t)ns);
    for (auto& s : strs) if (!ReadFString(dir, p, s)) return false;

    auto u32 = [&](size_t off) { uint32_t v; memcpy(&v, &dir[off], 4); return v; };
    const uint32_t NONE = 0xFFFFFFFFu;
    auto str = [&](uint32_t i) -> const std::string& { static const std::string e; return i < strs.size() ? strs[i] : e; };

    // Iterative walk: (directory index, path prefix). Budget guards against malformed cycles.
    std::vector<std::pair<uint32_t, std::string>> stack{ { 0u, mount } };
    size_t budget = (size_t)nd + (size_t)nf + 16;
    while (!stack.empty() && budget) {
        auto cur = std::move(stack.back()); stack.pop_back();
        const uint32_t di = cur.first;
        if (di >= (uint32_t)nd) continue;
        const size_t e = dirOff + (size_t)di * 16;
        const uint32_t name = u32(e), child = u32(e + 4), firstFile = u32(e + 12);
        std::string here = cur.second;
        if (name != NONE) here += str(name) + "/";
        for (uint32_t fi = firstFile; fi != NONE && fi < (uint32_t)nf && budget; --budget) {
            const size_t fe = fileOff + (size_t)fi * 12;
            std::string key = PackageKeyFromFile(here + str(u32(fe)));
            if (!key.empty()) keys.push_back(std::move(key));
            fi = u32(fe + 4);
        }
        for (uint32_t c = child; c != NONE && c < (uint32_t)nd && budget; --budget) {
            stack.emplace_back(c, here);
            c = u32(dirOff + (size_t)c * 16 + 8);
        }
    }
    return true;
}

static void FindUtocs(const std::wstring& dir, const std::wstring& rel, std::vector<std::wstring>& out)
{
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                FindUtocs(dir + L"\\" + n, rel + n + L"\\", out);
        } else if (n.size() > 5 && _wcsicmp(n.c_str() + n.size() - 5, L".utoc") == 0) {
            out.push_back(rel + n);
        }
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

// ==========================================================
//  UePackageIndex
// ==========================================================
UePackageIndex& UePackageIndex::Get()
{
    static UePackageIndex s;
    return s;
}

UePackageIndex::~UePackageIndex()
{
    if (m_thread.joinable()) m_thread.join();
}

void UePackageIndex::BuildAsync(const std::string& paksDir)
{
    {
        std::lock_guard<std::mutex> lk(m_mx);
        if (m_state == State::Building) return;
        m_state  = State::Building;
        m_status = "Scanning game packages...";
    }
    if (m_thread.joinable()) m_thread.join();
    m_thread = std::thread(&UePackageIndex::Worker, this, paksDir);
}

void UePackageIndex::Worker(std::string paksDir)
{
    const DWORD t0 = GetTickCount();
    const std::wstring root = Utf8ToWide(paksDir);
    DWORD a = GetFileAttributesW(root.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        std::lock_guard<std::mutex> lk(m_mx);
        m_state  = State::Failed;
        m_status = "Paks folder not found: " + paksDir;
        ++m_gen;
        return;
    }

    std::vector<std::wstring> utocs;
    FindUtocs(root, L"", utocs);

    std::unordered_map<uint64_t, Entry> map;
    map.reserve(300000);
    std::vector<std::string> containers;
    int mods = 0, failed = 0;
    std::vector<std::string> keys;
    for (const std::wstring& rel : utocs) {
        const std::wstring full = root + L"\\" + rel;
        // The game mounts a container through its .pak; a lone .utoc is never loaded.
        const std::wstring pak = full.substr(0, full.size() - 5) + L".pak";
        const bool isGlobal = _wcsicmp(rel.c_str(), L"global.utoc") == 0;
        if (!isGlobal && GetFileAttributesW(pak.c_str()) == INVALID_FILE_ATTRIBUTES) continue;

        keys.clear();
        if (!ReadUtocPackages(full, keys)) { if (!isGlobal) ++failed; continue; }
        if (containers.size() >= 0xFFFF) break;

        const std::string relU8 = WideToUtf8(rel);
        const std::string relLo = Lower(relU8);
        const bool isMod = relLo.compare(0, 5, "mods\\") == 0 || relLo.compare(0, 10, "logicmods\\") == 0 ||
                           relLo.compare(0, 6, "~mods\\") == 0;
        const uint16_t ci = (uint16_t)containers.size();
        containers.push_back(relU8);
        if (isMod) ++mods;
        for (const std::string& k : keys) {
            Entry& e = map[Fnv1a64(k)];
            if (isMod) { e.container = ci; e.flags |= 2; }
            else       { if (!(e.flags & 2)) e.container = ci; e.flags |= 1; }
        }
    }

    char buf[160];
    snprintf(buf, sizeof(buf), "%zu packages in %zu containers (%d mod%s)%s  [%.1f s]",
             map.size(), containers.size(), mods, mods == 1 ? "" : "s",
             failed ? "  -- some containers unreadable" : "", (GetTickCount() - t0) / 1000.0);

    std::lock_guard<std::mutex> lk(m_mx);
    m_map.swap(map);
    m_containers.swap(containers);
    m_state  = m_map.empty() ? State::Failed : State::Ready;
    m_status = m_map.empty() ? std::string("No readable .utoc containers in ") + paksDir : std::string(buf);
    ++m_gen;
}

UePackageIndex::State UePackageIndex::GetState() const
{
    std::lock_guard<std::mutex> lk(m_mx);
    return m_state;
}

std::string UePackageIndex::StatusText() const
{
    std::lock_guard<std::mutex> lk(m_mx);
    return m_status;
}

uint32_t UePackageIndex::Generation() const
{
    std::lock_guard<std::mutex> lk(m_mx);
    return m_gen;
}

UePkgHit UePackageIndex::Find(const std::string& path) const
{
    UePkgHit r;
    const std::string key = PackageKeyFromObjectPath(path);
    if (key.empty()) return r;
    std::lock_guard<std::mutex> lk(m_mx);
    if (m_state != State::Ready) return r;
    auto it = m_map.find(Fnv1a64(key));
    if (it == m_map.end()) return r;
    r.found      = true;
    r.mod        = (it->second.flags & 2) != 0;
    r.alsoInGame = r.mod && (it->second.flags & 1);
    if (it->second.container < m_containers.size()) r.container = m_containers[it->second.container];
    return r;
}
