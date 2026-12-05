// EffectDB.cpp -- loads res/effects/data.json (see header).
#include "moveset/data/EffectDB.h"
#include "moveset/data/MiniJson.h"
#include <cctype>

static std::string Lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }
static std::string Upper(std::string s) { for (char& c : s) c = (char)std::toupper((unsigned char)c); return s; }

// "/Game/a/X.X" and "/Game/a/X" compare equal (package part), case-insensitive.
static std::string PackageOf(const std::string& p)
{
    size_t slash = p.find_last_of('/');
    size_t dot   = p.find('.', slash == std::string::npos ? 0 : slash);
    return Lower(dot == std::string::npos ? p : p.substr(0, dot));
}

EffectDB& EffectDB::Get()
{
    static EffectDB s;
    return s;
}

void EffectDB::Load(const std::string& dataJsonPath)
{
    MiniJson::Value root;
    if (!MiniJson::ParseFile(dataJsonPath, root)) return;
    const MiniJson::Value* chars = root.Get("characters");
    if (!chars || chars->type != MiniJson::Value::Object) return;

    std::unordered_map<std::string, EffectAssetInfo> map;
    for (const auto& kv : chars->obj) {
        EffectAssetInfo info;
        info.code = Lower(kv.first);
        info.path = UePackagePath(kv.second.GetStr("path"));   // tolerate object paths
        const MiniJson::Value* fx = kv.second.Get("effects");
        if (fx && fx->type == MiniJson::Value::Array) {
            for (const auto& e : fx->arr) {
                EffectEntry en;
                en.id    = e.GetInt("id");
                en.kind  = e.GetStr("kind", "none");
                en.name  = e.GetStr("name");
                en.asset = e.GetStr("asset");
                const MiniJson::Value* fl = e.Get("flags");
                if (fl && fl->type == MiniJson::Value::Array)
                    for (const auto& f : fl->arr)
                        if (f.type == MiniJson::Value::String) en.flags += (en.flags.empty() ? "" : ", ") + f.str;
                info.effects.push_back(std::move(en));
            }
        }
        if (!info.path.empty()) map[info.code] = std::move(info);
    }
    if (map.empty()) return;
    m_byCode.swap(map);
    m_loaded = true;
}

const EffectAssetInfo* EffectDB::Find(const std::string& code) const
{
    auto it = m_byCode.find(Lower(code));
    return it != m_byCode.end() ? &it->second : nullptr;
}

const EffectAssetInfo* EffectDB::FindByPath(const std::string& path) const
{
    if (path.empty()) return nullptr;
    std::string pkg = PackageOf(path);
    for (const auto& kv : m_byCode)
        if (PackageOf(kv.second.path) == pkg) return &kv.second;
    return nullptr;
}

std::string UePackagePath(const std::string& path)
{
    size_t a = 0, b = path.size();
    while (a < b && (path[a] == ' ' || path[a] == '\t')) ++a;
    while (b > a && (path[b - 1] == ' ' || path[b - 1] == '\t')) --b;
    std::string p = path.substr(a, b - a);
    size_t slash = p.find_last_of('/');
    size_t dot   = p.find('.', slash == std::string::npos ? 0 : slash);
    if (dot != std::string::npos) p.resize(dot);
    return p;
}

std::string DefaultEffectAssetPath(const std::string& code)
{
    if (code.empty()) return {};
    if (const EffectAssetInfo* info = EffectDB::Get().Find(code)) return info->path;
    std::string lo = Lower(code), up = Upper(code);
    return "/Game/Effect/Polariswork/Character/" + lo + "/DA_CharacterEffect_" + up;
}

std::string DefaultCharActorPath(const std::string& code)
{
    if (code.empty()) return {};
    return "/Game/Character/Blueprints/BP_Character_" + Upper(code);
}
