#pragma once
// -------------------------------------------------------------
//  UE asset manifests of a moveset (read by the Loader's patcher_effects when the moveset is
//  injected onto another character slot). All paths are package paths, like cinematic.json
//  (the Loader appends ".Name" / ".Name_C" itself); object paths from older files
//  ("/Game/a/B.B") are normalized on load. Each file: the Loader uses override || source.
//
//  <moveset>/polaris/effect.json
//    {
//      "code": "swl",
//      "data_asset": "/Game/Effect/Polariswork/Character/swl/DA_CharacterEffect_SWL",  // source character's
//      "override": "",                // user path (a UE-mod data asset); empty = use data_asset
//      "char_actor": "/Game/Character/Blueprints/BP_Character_SWL",
//      "char_actor_override": ""
//    }
//  <moveset>/polaris/sound.json
//    {
//      "code": "swl",
//      "data_asset": "/Game/Sound/Character/SWL/SDA_BankCharaSWL",
//      "override": ""
//    }
//  The effect LIST is never stored here: it belongs to the data asset (vanilla: EffectDB;
//  custom: whatever the user's UE mod contains).
// -------------------------------------------------------------
#include <string>

struct EffectManifest {
    bool        loaded = false;     // file read (or created) for the current folder
    std::string code;
    std::string dataAsset;
    std::string overridePath;
    std::string charActor;
    std::string charActorOverride;

    const std::string& EffectivePath() const { return overridePath.empty() ? dataAsset : overridePath; }
    const std::string& EffectiveActor() const { return charActorOverride.empty() ? charActor : charActorOverride; }
};

// Defaults for a character code (DB path for the data asset, standard character BP path).
EffectManifest MakeDefaultEffectManifest(const std::string& code);

// Loads <folderPath>/polaris/effect.json; `loaded` is false if the file is missing/unreadable.
EffectManifest LoadEffectManifest(const std::string& folderPath);

// Writes <folderPath>/polaris/effect.json. Returns false on I/O error.
bool SaveEffectManifest(const std::string& folderPath, const EffectManifest& man);


struct SoundManifest {
    bool        loaded = false;
    std::string code;
    std::string dataAsset;          // SDA_BankChara<CODE> package path
    std::string overridePath;

    const std::string& EffectivePath() const { return overridePath.empty() ? dataAsset : overridePath; }
};

// "/Game/Sound/Character/<CODE>/SDA_BankChara<CODE>" (every character, DLC included, 3.03).
std::string DefaultSoundBankPath(const std::string& code);

SoundManifest MakeDefaultSoundManifest(const std::string& code);
SoundManifest LoadSoundManifest(const std::string& folderPath);      // <folder>/polaris/sound.json
bool          SaveSoundManifest(const std::string& folderPath, const SoundManifest& man);
