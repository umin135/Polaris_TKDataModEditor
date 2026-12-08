// EffectManifest.cpp -- read/write <moveset>/polaris/effect.json and sound.json (see header).
#include "moveset/data/EffectManifest.h"
#include "moveset/data/EffectDB.h"
#include "moveset/data/MiniJson.h"
#include <cctype>
#include <cstdio>
#include <windows.h>

static std::string LowerStr(const std::string& s)
{
    std::string r;
    for (char c : s) r += (char)std::tolower((unsigned char)c);
    return r;
}

static std::string UpperStr(const std::string& s)
{
    std::string r;
    for (char c : s) r += (char)std::toupper((unsigned char)c);
    return r;
}

static FILE* OpenPolarisFile(const std::string& folderPath, const char* name)
{
    std::string dir = folderPath + "\\polaris";
    CreateDirectoryA(dir.c_str(), nullptr);
    FILE* f = nullptr;
    if (fopen_s(&f, (dir + "\\" + name).c_str(), "w") != 0) return nullptr;
    return f;
}

// ==========================================================
//  effect.json
// ==========================================================
EffectManifest MakeDefaultEffectManifest(const std::string& code)
{
    EffectManifest m;
    m.code      = LowerStr(code);
    m.dataAsset = DefaultEffectAssetPath(m.code);
    m.charActor = DefaultCharActorPath(m.code);
    m.loaded    = !m.code.empty();
    return m;
}

EffectManifest LoadEffectManifest(const std::string& folderPath)
{
    EffectManifest m;
    MiniJson::Value root;
    if (!MiniJson::ParseFile(folderPath + "\\polaris\\effect.json", root) || root.type != MiniJson::Value::Object)
        return m;
    // Older files stored object paths ("/Game/a/B.B"); keep everything in package form.
    m.code              = root.GetStr("code");
    m.dataAsset         = UePackagePath(root.GetStr("data_asset"));
    m.overridePath      = UePackagePath(root.GetStr("override"));
    m.charActor         = UePackagePath(root.GetStr("char_actor"));
    m.charActorOverride = UePackagePath(root.GetStr("char_actor_override"));
    if (m.charActor.empty()) m.charActor = DefaultCharActorPath(m.code);
    if (m.overridePath == m.dataAsset) m.overridePath.clear();
    if (m.charActorOverride == m.charActor) m.charActorOverride.clear();
    m.loaded = true;
    return m;
}

bool SaveEffectManifest(const std::string& folderPath, const EffectManifest& man)
{
    FILE* f = OpenPolarisFile(folderPath, "effect.json");
    if (!f) return false;
    using MiniJson::Quote;
    fprintf(f, "{\n");
    fprintf(f, "  \"code\": %s,\n",                Quote(man.code).c_str());
    fprintf(f, "  \"data_asset\": %s,\n",          Quote(UePackagePath(man.dataAsset)).c_str());
    fprintf(f, "  \"override\": %s,\n",            Quote(UePackagePath(man.overridePath)).c_str());
    fprintf(f, "  \"char_actor\": %s,\n",          Quote(UePackagePath(man.charActor)).c_str());
    fprintf(f, "  \"char_actor_override\": %s\n",  Quote(UePackagePath(man.charActorOverride)).c_str());
    fprintf(f, "}\n");
    fclose(f);
    return true;
}

// ==========================================================
//  sound.json
// ==========================================================
std::string DefaultSoundBankPath(const std::string& code)
{
    if (code.empty()) return {};
    const std::string up = UpperStr(code);
    return "/Game/Sound/Character/" + up + "/SDA_BankChara" + up;
}

SoundManifest MakeDefaultSoundManifest(const std::string& code)
{
    SoundManifest m;
    m.code      = LowerStr(code);
    m.dataAsset = DefaultSoundBankPath(m.code);
    m.loaded    = !m.code.empty();
    return m;
}

SoundManifest LoadSoundManifest(const std::string& folderPath)
{
    SoundManifest m;
    MiniJson::Value root;
    if (!MiniJson::ParseFile(folderPath + "\\polaris\\sound.json", root) || root.type != MiniJson::Value::Object)
        return m;
    m.code         = root.GetStr("code");
    m.dataAsset    = UePackagePath(root.GetStr("data_asset"));
    m.overridePath = UePackagePath(root.GetStr("override"));
    if (m.dataAsset.empty()) m.dataAsset = DefaultSoundBankPath(m.code);
    if (m.overridePath == m.dataAsset) m.overridePath.clear();
    m.loaded = true;
    return m;
}

bool SaveSoundManifest(const std::string& folderPath, const SoundManifest& man)
{
    FILE* f = OpenPolarisFile(folderPath, "sound.json");
    if (!f) return false;
    using MiniJson::Quote;
    fprintf(f, "{\n");
    fprintf(f, "  \"code\": %s,\n",       Quote(man.code).c_str());
    fprintf(f, "  \"data_asset\": %s,\n", Quote(UePackagePath(man.dataAsset)).c_str());
    fprintf(f, "  \"override\": %s\n",    Quote(UePackagePath(man.overridePath)).c_str());
    fprintf(f, "}\n");
    fclose(f);
    return true;
}
