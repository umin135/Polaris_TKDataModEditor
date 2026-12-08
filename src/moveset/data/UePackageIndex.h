#pragma once
// -------------------------------------------------------------
//  UePackageIndex -- which UE packages exist in the game and in installed mods, read straight
//  from the IoStore containers' .utoc directory index (stored uncompressed: no .ucas reads, no
//  Oodle, no mappings). Answers "is /Game/... present, and does a mod provide it?" for the UE
//  Data window (character BP, effect data asset, cinematic sequences). Package CONTENTS are not
//  read -- the vanilla effect lists come from EffectDB.
//
//  Scans <game>\Polaris\Content\Paks recursively like the game's pak mounter: a .utoc counts
//  only with its sibling .pak (global.utoc excepted). Containers under Paks\Mods or
//  Paks\LogicMods are mods; a package present in both is reported as provided by the mod.
//  The scan runs on a background thread (~0.5 s for the full game + mods).
// -------------------------------------------------------------
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct UePkgHit {
    bool        found       = false;
    bool        mod         = false;   // provided by a mod container
    bool        alsoInGame  = false;   // mod hit that overrides a vanilla package
    std::string container;             // providing .utoc, relative to the Paks folder
};

class UePackageIndex
{
public:
    enum class State { NotBuilt, Building, Ready, Failed };

    static UePackageIndex& Get();
    ~UePackageIndex();

    // Starts a (re)scan of <paksDir> on a background thread unless one is running.
    void BuildAsync(const std::string& paksDir);

    State       GetState() const;
    std::string StatusText() const;     // one line for the UI
    uint32_t    Generation() const;     // bumps after every finished scan (cache invalidation)

    // Object path "/Game/a/B.B", class path "/Game/a/BP.BP_C" or package "/Game/a/B".
    // Only /Game/ and /Engine/ roots are resolvable. Not-ready -> found=false.
    UePkgHit Find(const std::string& path) const;

private:
    UePackageIndex() = default;
    struct Entry { uint16_t container; uint8_t flags; };   // flags: 1 = in game, 2 = in mod
    void Worker(std::string paksDir);

    mutable std::mutex                       m_mx;
    std::unordered_map<uint64_t, Entry>      m_map;         // hash(lower "polaris/content/a/b") -> entry
    std::vector<std::string>                 m_containers;
    State                                    m_state = State::NotBuilt;
    std::string                              m_status;
    uint32_t                                 m_gen = 0;
    std::thread                              m_thread;
};
