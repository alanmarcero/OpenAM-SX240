/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#if __has_include("ExtendedSettings.h")
#include "ExtendedSettings.h"
#else
#include <juce_audio_processors/juce_audio_processors.h>
#include <cstdint>
#include <cstddef>

namespace suite
{
inline uint64_t fnv1a64(const void *data, size_t len) noexcept
{
    uint64_t h = 14695981039346656037ULL;
    const auto *p = static_cast<const uint8_t *>(data);
    if (p == nullptr)
        return h;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}
} // namespace suite
#endif

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace suite
{

// Standardized categories matching commercial preset browsers (preserving native categories separately).
inline const std::vector<juce::String> &standardCategories()
{
    static const std::vector<juce::String> kCats = {
        "All", "Bass", "Lead", "Pad", "Keys", "Pluck", "Brass",
        "Strings", "Arp/Seq", "FX", "Percussion/Drum", "Kit", "Init/Other"
    };
    return kCats;
}

inline const std::vector<juce::String> &standardStyleTags()
{
    static const std::vector<juce::String> kTags = {
        "Warm", "Bright", "Dark", "FM", "Acid", "Mono", "Poly", "Unison", "Single", "Multi/Perf"
    };
    return kTags;
}

inline juce::String mapNativeCategoryToStandard(const juce::String &nativeCat, const juce::String &patchName = {})
{
    auto classify = [](const juce::String &s) -> juce::String {
        const auto lc = s.trim().toLowerCase();
        if (lc.isEmpty() || lc == "no cat" || lc == "none" || lc == "other" || lc == "off")
            return {};
        if (lc.contains("bass") || lc.startsWith("ba ") || lc.startsWith("bs ")) return "Bass";
        if (lc.contains("lead") || lc.contains("solo") || lc.startsWith("ld ")) return "Lead";
        if (lc.contains("pad") || lc.contains("ambient") || lc.contains("atmos") || lc.contains("sweep")
            || lc.startsWith("pd "))
            return "Pad";
        if (lc.contains("key") || lc.contains("piano") || lc.contains("organ") || lc.contains("clav")
            || lc.contains("ep") || lc.startsWith("ky ") || lc.startsWith("or ") || lc.startsWith("pi "))
            return "Keys";
        if (lc.contains("pluck") || lc.contains("guitar") || lc.contains("harp") || lc.contains("bell")
            || lc.contains("mallet") || lc.startsWith("pl ") || lc.startsWith("gt ") || lc.startsWith("bl "))
            return "Pluck";
        if (lc.contains("brass") || lc.contains("horn") || lc.contains("wood") || lc.contains("reed")
            || lc.contains("wind") || lc.startsWith("br "))
            return "Brass";
        if (lc.contains("string") || lc.contains("choir") || lc.contains("vox") || lc.contains("orch")
            || lc.startsWith("st "))
            return "Strings";
        if (lc.contains("arp") || lc.contains("seq") || lc.contains("rhythm") || lc.contains("pulse")
            || lc.startsWith("ar ") || lc.startsWith("sq "))
            return "Arp/Seq";
        if (lc.contains("fx") || lc.contains("sfx") || lc.contains("noise") || lc.contains("hit")
            || lc.contains("modular"))
            return "FX";
        if (lc.contains("kit")) return "Kit";
        if (lc.contains("drum") || lc.contains("perc") || lc.contains("kick") || lc.contains("clap")
            || lc.contains("hat") || lc.contains("snare") || lc.contains("tom") || lc.startsWith("dr "))
            return "Percussion/Drum";
        if (lc.contains("mono")) return "Lead";
        if (lc.contains("poly") || lc.contains("stab")) return "Keys";
        return {};
    };
    const auto byCat = classify(nativeCat);
    if (byCat.isNotEmpty())
        return byCat;
    const auto byName = classify(patchName);
    return byName.isNotEmpty() ? byName : juce::String("Init/Other");
}

inline bool isInitPatchName(const juce::String &rawName)
{
    auto lc = rawName.trim().toLowerCase();
    // Strip leading numeric slot prefix such as "001 " or "12: " before checking init markers.
    int i = 0;
    while (i < lc.length() && i < 4 && juce::CharacterFunctions::isDigit(lc[i]))
        ++i;
    if (i > 0 && i < lc.length() && (lc[i] == ' ' || lc[i] == '-' || lc[i] == ':')) {
        while (i < lc.length() && (lc[i] == ' ' || lc[i] == '-' || lc[i] == ':'))
            ++i;
        lc = lc.substring(i).trim();
    }
    if (lc.isEmpty() || lc == "init" || lc == "init patch" || lc == "init sound" || lc == "init program"
        || lc == "init voice" || lc == "init preset" || lc == "init perf" || lc == "init performance"
        || lc == "default" || lc == "default program" || lc == "empty" || lc == "<empty>" || lc == "---") {
        return true;
    }
    return lc.startsWith("init ") || lc.startsWith("init-") || lc.startsWith("init_")
           || lc.startsWith("-- init") || lc.startsWith("initialized");
}

struct PatchMetaOverlay
{
    juce::String customCategory;
    juce::String author;
    juce::String notes;
    juce::StringArray tags;
    bool favorite = false;
};

struct PatchRecord
{
    juce::String uri;            // Stable key: "<bankId>::<slotIndex>" or file path
    juce::String bankId;
    int bankIndex = 0;
    int slotIndex = 0;
    juce::String name;
    juce::String nativeCategory;
    juce::String stdCategory = "Init/Other";
    uint64_t contentHash = 0;
    bool readOnly = true;
    juce::File sourceFile;
};

enum class BankKind : int
{
    Factory = 0,
    HardwareRom = 1,
    Cartridge = 2,
    User = 3
};

struct BankRecord
{
    juce::String id;
    juce::String name;
    BankKind kind = BankKind::Factory;
    bool readOnly = true;
    int originalIndex = 0;
    juce::File folderPath;
    std::vector<PatchRecord> patches;
};

struct CartridgeSlot
{
    juce::String slotId;
    juce::String label;
    juce::String loadedPath;
};

struct ExternalSource
{
    juce::String id;
    juce::String path;
    bool isFile = false;
    bool enabled = true;
};

struct MidiBankAssignment
{
    int msb = 0;
    int lsb = 0;
    juce::String bankId;
};

struct PlaylistEntry
{
    juce::String patchUri;
    int programChangeSlot = -1; // -1 = unmapped, 0..127 = PC number
};

struct Playlist
{
    juce::String id;
    juce::String name;
    std::vector<PlaylistEntry> entries;
};

enum class PatchSort : int
{
    Default = 0,
    NameAsc = 1,
    NameDesc = 2,
    CategoryAsc = 3,
    BankAsc = 4
};

struct PatchQueryFilter
{
    juce::String searchText;
    juce::String bankId;       // empty = All Banks
    juce::String playlistId;   // non-empty overrides bankId
    juce::String category;     // empty or "All" = All
    juce::StringArray requiredTags;
    bool favoritesOnly = false;
    bool recentsOnly = false;
    bool hideDuplicates = false;
    bool hideInit = false;
    PatchSort sort = PatchSort::Default;
};

// Non-destructive delta database + full bank/cartridge/external-source/playlist manager.
// Raw .syx/.mid/.prm/.zip/ROM files remain untouched on disk; all favorites, tags, author/notes,
// bank drag-reorder, external sources, MIDI bank select mappings, playlists, recents, and
// default patch are persisted in patch-db.json.
class PatchBankManager final
{
public:
    explicit PatchBankManager(juce::String pluginName = "OpenAM")
        : pluginName_(std::move(pluginName))
    {
    }

    void setDatabaseFile(const juce::File &file)
    {
        dbFile_ = file;
        loadDatabase();
    }

    juce::File databaseFile() const
    {
        if (dbFile_ != juce::File())
            return dbFile_;
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile(pluginName_)
            .getChildFile("patch-db.json");
    }

    juce::File zipCacheDirectory() const
    {
        return databaseFile().getParentDirectory().getChildFile("zip-cache");
    }

    void setBanks(std::vector<BankRecord> banks)
    {
        banks_ = std::move(banks);
        applyPersistedBankOrder();
    }

    const std::vector<BankRecord> &banks() const noexcept { return banks_; }

    juce::String bankNameForId(const juce::String &bankId) const
    {
        for (const auto &b : banks_) {
            if (b.id == bankId)
                return b.name;
        }
        return {};
    }

    // Drag-and-drop bank reorder persisted across launches.
    bool moveBank(int fromIndex, int toIndex)
    {
        const int n = static_cast<int>(banks_.size());
        if (fromIndex < 0 || fromIndex >= n || toIndex < 0 || toIndex >= n || fromIndex == toIndex)
            return false;
        BankRecord moved = std::move(banks_[static_cast<size_t>(fromIndex)]);
        banks_.erase(banks_.begin() + fromIndex);
        banks_.insert(banks_.begin() + toIndex, std::move(moved));

        bankOrder_.clear();
        for (const auto &b : banks_)
            bankOrder_.add(b.id);
        saveDatabase();
        return true;
    }

    // Metadata overlay accessors (non-destructive)
    PatchMetaOverlay metadataFor(const juce::String &uri) const
    {
        const auto it = overlays_.find(uri);
        return (it != overlays_.end()) ? it->second : PatchMetaOverlay{};
    }

    void setMetadata(const juce::String &uri, const PatchMetaOverlay &meta)
    {
        overlays_[uri] = meta;
        saveDatabase();
    }

    bool isFavorite(const juce::String &uri) const
    {
        const auto it = overlays_.find(uri);
        return it != overlays_.end() && it->second.favorite;
    }

    void setFavorite(const juce::String &uri, bool fav)
    {
        overlays_[uri].favorite = fav;
        saveDatabase();
    }

    void toggleFavorite(const juce::String &uri)
    {
        setFavorite(uri, !isFavorite(uri));
    }

    // Standard tags combined with all user-applied tags in overlays_ (case-insensitive dedup).
    std::vector<juce::String> allTags() const
    {
        std::vector<juce::String> result = standardStyleTags();
        std::set<juce::String> seenLower;
        for (const auto &t : result)
            seenLower.insert(t.toLowerCase());
        std::vector<juce::String> custom;
        for (const auto &kv : overlays_) {
            for (const auto &rawTag : kv.second.tags) {
                const auto trimmed = rawTag.trim();
                if (trimmed.isNotEmpty() && seenLower.insert(trimmed.toLowerCase()).second)
                    custom.push_back(trimmed);
            }
        }
        std::sort(custom.begin(), custom.end(), [](const juce::String &a, const juce::String &b) {
            return a.compareIgnoreCase(b) < 0;
        });
        result.insert(result.end(), custom.begin(), custom.end());
        return result;
    }

    void recordRecent(const juce::String &uri)
    {
        if (uri.isEmpty())
            return;
        if (!recents_.isEmpty() && recents_[0] == uri)
            return;
        recents_.removeString(uri);
        recents_.insert(0, uri);
        while (recents_.size() > 32)
            recents_.remove(recents_.size() - 1);
        saveDatabase();
    }

    const juce::StringArray &recents() const noexcept { return recents_; }

    void setDefaultPatchUri(const juce::String &uri)
    {
        defaultPatchUri_ = uri;
        saveDatabase();
    }

    const juce::String &defaultPatchUri() const noexcept { return defaultPatchUri_; }

    // Connected external patch sources (folders or single files / .zip archives).
    // Removing or disabling a source never deletes files on disk.
    const std::vector<ExternalSource> &externalSources() const noexcept { return externalSources_; }

    juce::String addExternalSource(const juce::File &target, bool persist = true)
    {
        if (target == juce::File())
            return {};
        const auto normPath = target.getFullPathName();
        for (auto &src : externalSources_) {
            if (src.path.equalsIgnoreCase(normPath)) {
                src.enabled = true;
                if (persist)
                    saveDatabase();
                return src.id;
            }
        }
        ExternalSource src;
        const uint64_t baseHash = fnv1a64(normPath.toLowerCase().toRawUTF8(), normPath.toLowerCase().getNumBytesAsUTF8());
        uint64_t salt = static_cast<uint64_t>(externalSources_.size() + 1);
        do {
            src.id = "src_" + juce::String::toHexString(static_cast<juce::int64>(baseHash ^ salt++));
        } while (std::any_of(externalSources_.begin(), externalSources_.end(),
                             [&](const ExternalSource &e) { return e.id == src.id; }));
        src.path = normPath;
        src.isFile = !target.isDirectory();
        src.enabled = true;
        externalSources_.push_back(src);
        if (persist)
            saveDatabase();
        return src.id;
    }

    bool removeExternalSource(const juce::String &idOrPath)
    {
        const auto before = externalSources_.size();
        externalSources_.erase(std::remove_if(externalSources_.begin(), externalSources_.end(),
                                              [&](const ExternalSource &s) {
                                                  return s.id == idOrPath || s.path.equalsIgnoreCase(idOrPath);
                                              }),
                               externalSources_.end());
        if (externalSources_.size() == before)
            return false;
        saveDatabase();
        return true;
    }

    bool setExternalSourceEnabled(const juce::String &idOrPath, bool enabled)
    {
        for (auto &s : externalSources_) {
            if (s.id == idOrPath || s.path.equalsIgnoreCase(idOrPath)) {
                s.enabled = enabled;
                saveDatabase();
                return true;
            }
        }
        return false;
    }

    // MIDI Bank Select (CC0 MSB / CC32 LSB) -> Bank ID mapping.
    const std::vector<MidiBankAssignment> &midiBankAssignments() const noexcept { return midiBankAssignments_; }

    bool assignMidiBank(int msb, int lsb, const juce::String &bankId)
    {
        if (msb < 0 || msb > 127 || lsb < 0 || lsb > 127 || bankId.isEmpty())
            return false;
        midiBankAssignments_.erase(std::remove_if(midiBankAssignments_.begin(), midiBankAssignments_.end(),
                                                  [&](const MidiBankAssignment &m) {
                                                      return m.bankId == bankId || (m.msb == msb && m.lsb == lsb);
                                                  }),
                                   midiBankAssignments_.end());
        midiBankAssignments_.push_back({msb, lsb, bankId});
        saveDatabase();
        return true;
    }

    bool clearMidiBankAssignment(const juce::String &bankId)
    {
        const auto before = midiBankAssignments_.size();
        midiBankAssignments_.erase(std::remove_if(midiBankAssignments_.begin(), midiBankAssignments_.end(),
                                                  [&](const MidiBankAssignment &m) { return m.bankId == bankId; }),
                                   midiBankAssignments_.end());
        if (midiBankAssignments_.size() == before)
            return false;
        saveDatabase();
        return true;
    }

    std::pair<int, int> midiBankAssignmentFor(const juce::String &bankId) const
    {
        for (const auto &m : midiBankAssignments_) {
            if (m.bankId == bankId)
                return {m.msb, m.lsb};
        }
        return {-1, -1};
    }

    juce::String resolveMidiBank(int msb, int lsb) const
    {
        if (msb < 0 || msb > 127 || lsb < 0 || lsb > 127)
            return {};
        for (const auto &m : midiBankAssignments_) {
            if (m.msb == msb && m.lsb == lsb)
                return m.bankId;
        }
        return {};
    }

    // Playlists / Stage Setlists
    const std::vector<Playlist> &playlists() const noexcept { return playlists_; }

    juce::String createPlaylist(const juce::String &name)
    {
        Playlist pl;
        const uint64_t baseHash = fnv1a64(name.toRawUTF8(), name.getNumBytesAsUTF8());
        uint64_t salt = static_cast<uint64_t>(playlists_.size() + 1);
        auto idExists = [this](const juce::String &candidate) {
            return std::any_of(playlists_.begin(), playlists_.end(),
                               [&](const Playlist &existing) { return existing.id == candidate; });
        };
        do {
            pl.id = "pl_" + juce::String::toHexString(static_cast<juce::int64>(baseHash ^ salt++));
        } while (idExists(pl.id));
        pl.name = name.trim().isEmpty() ? "Setlist" : name.trim();
        playlists_.push_back(pl);
        saveDatabase();
        return pl.id;
    }

    bool renamePlaylist(const juce::String &playlistId, const juce::String &newName)
    {
        for (auto &pl : playlists_) {
            if (pl.id == playlistId) {
                pl.name = newName.trim().isEmpty() ? pl.name : newName.trim();
                saveDatabase();
                return true;
            }
        }
        return false;
    }

    bool deletePlaylist(const juce::String &playlistId)
    {
        const auto before = playlists_.size();
        playlists_.erase(std::remove_if(playlists_.begin(), playlists_.end(),
                                        [&](const Playlist &pl) { return pl.id == playlistId; }),
                         playlists_.end());
        if (playlists_.size() == before)
            return false;
        saveDatabase();
        return true;
    }

    bool addToPlaylist(const juce::String &playlistId, const juce::String &patchUri, int pcSlot = -1)
    {
        for (auto &pl : playlists_) {
            if (pl.id != playlistId)
                continue;
            pl.entries.push_back({patchUri, (pcSlot >= 0 && pcSlot <= 127) ? pcSlot : -1});
            saveDatabase();
            return true;
        }
        return false;
    }

    bool removeFromPlaylist(const juce::String &playlistId, int entryIndex)
    {
        for (auto &pl : playlists_) {
            if (pl.id != playlistId)
                continue;
            if (entryIndex < 0 || entryIndex >= static_cast<int>(pl.entries.size()))
                return false;
            pl.entries.erase(pl.entries.begin() + entryIndex);
            saveDatabase();
            return true;
        }
        return false;
    }

    juce::String resolvePlaylistProgramChange(const juce::String &playlistId, int pcNumber) const
    {
        if (pcNumber < 0 || pcNumber > 127)
            return {};
        for (const auto &pl : playlists_) {
            if (pl.id != playlistId)
                continue;
            for (const auto &e : pl.entries) {
                if (e.programChangeSlot == pcNumber)
                    return e.patchUri;
            }
        }
        return {};
    }

    // Virtual Cartridge Slots (JX8P M-16C, ProphetVS, TX802, NL1 PCMCIA, QS61 QCards)
    void setCartridgeSlots(std::vector<CartridgeSlot> slots)
    {
        cartridges_ = std::move(slots);
        for (auto &c : cartridges_) {
            const auto it = savedCartridgePaths_.find(c.slotId);
            if (it != savedCartridgePaths_.end() && c.loadedPath.isEmpty())
                c.loadedPath = it->second;
        }
    }

    const std::vector<CartridgeSlot> &cartridgeSlots() const noexcept { return cartridges_; }

    void setCartridgePath(const juce::String &slotId, const juce::String &path)
    {
        savedCartridgePaths_[slotId] = path;
        for (auto &c : cartridges_) {
            if (c.slotId == slotId)
                c.loadedPath = path;
        }
        saveDatabase();
    }

    const PatchRecord *findByUri(const juce::String &uri) const noexcept
    {
        for (const auto &b : banks_) {
            for (const auto &p : b.patches) {
                if (p.uri == uri)
                    return &p;
            }
        }
        return nullptr;
    }

    // Multi-axis search, category, tag, favorites, recents, playlist, init filter, sort, and hash-dedup.
    std::vector<PatchRecord> query(const PatchQueryFilter &f) const
    {
        std::vector<PatchRecord> candidates;
        if (f.playlistId.isNotEmpty()) {
            for (const auto &pl : playlists_) {
                if (pl.id != f.playlistId)
                    continue;
                for (const auto &e : pl.entries) {
                    if (const auto *rec = findByUri(e.patchUri))
                        candidates.push_back(*rec);
                }
                break;
            }
        } else if (f.recentsOnly) {
            for (const auto &u : recents_) {
                if (const auto *rec = findByUri(u))
                    candidates.push_back(*rec);
            }
        } else {
            for (const auto &b : banks_) {
                if (f.bankId.isNotEmpty() && b.id != f.bankId)
                    continue;
                for (const auto &p : b.patches)
                    candidates.push_back(p);
            }
        }

        const juce::String needle = f.searchText.trim().toLowerCase();
        std::set<uint64_t> seenHashes;
        std::vector<PatchRecord> results;
        results.reserve(candidates.size());

        static const PatchMetaOverlay kEmptyMeta{};
        for (const auto &p : candidates) {
            const auto metaIt = overlays_.find(p.uri);
            const auto &meta = (metaIt != overlays_.end()) ? metaIt->second : kEmptyMeta;
            if (f.favoritesOnly && !meta.favorite)
                continue;
            if (f.hideInit && isInitPatchName(p.name))
                continue;

            const juce::String effCat = meta.customCategory.isNotEmpty() ? meta.customCategory : p.stdCategory;
            if (f.category.isNotEmpty() && f.category != "All"
                && !effCat.equalsIgnoreCase(f.category)
                && !p.nativeCategory.equalsIgnoreCase(f.category)) {
                continue;
            }

            bool tagsOk = true;
            for (const auto &req : f.requiredTags) {
                if (!meta.tags.contains(req, true)) {
                    tagsOk = false;
                    break;
                }
            }
            if (!tagsOk)
                continue;

            if (needle.isNotEmpty()) {
                const bool matchName = p.name.toLowerCase().contains(needle);
                const bool matchCat = effCat.toLowerCase().contains(needle) || p.nativeCategory.toLowerCase().contains(needle);
                const bool matchAuthor = meta.author.toLowerCase().contains(needle);
                const bool matchNotes = meta.notes.toLowerCase().contains(needle);
                const bool matchBank = bankNameForId(p.bankId).toLowerCase().contains(needle);
                bool matchTag = false;
                for (const auto &t : meta.tags) {
                    if (t.toLowerCase().contains(needle)) {
                        matchTag = true;
                        break;
                    }
                }
                if (!matchName && !matchCat && !matchAuthor && !matchNotes && !matchBank && !matchTag)
                    continue;
            }

            if (f.hideDuplicates && p.contentHash != 0) {
                if (!seenHashes.insert(p.contentHash).second)
                    continue;
            }
            results.push_back(p);
        }

        if (f.sort != PatchSort::Default && results.size() > 1) {
            std::map<juce::String, juce::String> bankNames;
            if (f.sort == PatchSort::BankAsc) {
                for (const auto &b : banks_)
                    bankNames[b.id] = b.name;
            }
            auto effCategory = [this](const PatchRecord &p) -> juce::String {
                const auto it = overlays_.find(p.uri);
                if (it != overlays_.end() && it->second.customCategory.isNotEmpty())
                    return it->second.customCategory;
                return p.nativeCategory.isNotEmpty() ? p.nativeCategory : p.stdCategory;
            };
            std::stable_sort(results.begin(), results.end(), [&](const PatchRecord &a, const PatchRecord &b) {
                switch (f.sort) {
                case PatchSort::NameAsc:
                    return a.name.compareNatural(b.name) < 0;
                case PatchSort::NameDesc:
                    return b.name.compareNatural(a.name) < 0;
                case PatchSort::CategoryAsc: {
                    const int c = effCategory(a).compareIgnoreCase(effCategory(b));
                    return c != 0 ? (c < 0) : (a.name.compareNatural(b.name) < 0);
                }
                case PatchSort::BankAsc: {
                    const auto na = bankNames[a.bankId];
                    const auto nb = bankNames[b.bankId];
                    const int c = na.compareNatural(nb);
                    if (c != 0) return c < 0;
                    return a.slotIndex != b.slotIndex ? (a.slotIndex < b.slotIndex)
                                                      : (a.name.compareNatural(b.name) < 0);
                }
                case PatchSort::Default:
                default:
                    return false;
                }
            });
        }
        return results;
    }

    // Collects patch files recursively from a folder or single file, expanding .zip banks into zipCacheDir.
    // Cache folders are keyed by path + file size + modification time so rescans stay fast.
    static std::vector<juce::File> collectPatchFiles(const juce::File &root,
                                                     const juce::String &extensionsCsv,
                                                     const juce::File &zipCacheDir,
                                                     bool recursive = true)
    {
        static constexpr int64_t kMaxArchiveBytes = 64LL * 1024LL * 1024LL;
        std::vector<juce::File> out;
        if (root == juce::File() || !root.exists())
            return out;

        const auto allowedExts = parseExtensionList(extensionsCsv);
        auto matchesExt = [&](const juce::File &f) {
            return fileMatchesExtensions(f.getFileName(), allowedExts);
        };
        auto expandZip = [&](const juce::File &zipFile) {
            if (zipCacheDir == juce::File() || !zipFile.existsAsFile())
                return;
            const int64_t sz = zipFile.getSize();
            if (sz <= 0 || sz > kMaxArchiveBytes)
                return;
            const juce::String sig = zipFile.getFullPathName().toLowerCase()
                                   + "|" + juce::String(sz)
                                   + "|" + juce::String(zipFile.getLastModificationTime().toMilliseconds())
                                   + "|" + allowedExts.joinIntoString(";");
            const uint64_t h = fnv1a64(sig.toRawUTF8(), sig.getNumBytesAsUTF8());
            const auto cacheFolder = zipCacheDir.getChildFile(juce::String::toHexString(static_cast<juce::int64>(h)));
            const auto marker = cacheFolder.getChildFile(".ok");
            if (marker.existsAsFile() && marker.loadFileAsString() == sig) {
                for (const auto &cf : cacheFolder.findChildFiles(juce::File::findFiles, false)) {
                    if (matchesExt(cf))
                        out.push_back(cf);
                }
                return;
            }
            if (cacheFolder.isDirectory())
                cacheFolder.deleteRecursively();
            std::vector<juce::File> extracted;
            if (extractZipToFolder(zipFile, cacheFolder, extracted, allowedExts.joinIntoString(";"))) {
                marker.replaceWithText(sig);
                out.insert(out.end(), extracted.begin(), extracted.end());
            }
        };

        if (!root.isDirectory()) {
            if (root.hasFileExtension(".zip"))
                expandZip(root);
            else if (matchesExt(root))
                out.push_back(root);
            return out;
        }

        const bool skipCacheSubtree = (zipCacheDir != juce::File() && zipCacheDir.isAChildOf(root));
        const auto items = root.findChildFiles(juce::File::findFiles, recursive);
        for (const auto &f : items) {
            if (f.isSymbolicLink())
                continue;
            if (skipCacheSubtree && f.isAChildOf(zipCacheDir))
                continue;
            if (f.hasFileExtension(".zip"))
                expandZip(f);
            else if (matchesExt(f))
                out.push_back(f);
        }

        std::sort(out.begin(), out.end(), [](const juce::File &a, const juce::File &b) {
            return a.getFullPathName().compareNatural(b.getFullPathName()) < 0;
        });
        return out;
    }

    // Portable .zip pack export / import (using JUCE built-in ZipFile / ZipFile::Builder).
    static bool exportFilesToZip(const juce::File &destZip, const std::vector<juce::File> &files)
    {
        if (destZip == juce::File())
            return false;
        juce::ZipFile::Builder builder;
        std::set<juce::String> usedNames;
        for (const auto &f : files) {
            if (!f.existsAsFile())
                continue;
            const auto storedName = makeUniqueLeafName(f.getFileName(), usedNames);
            if (storedName.isNotEmpty())
                builder.addFile(f, 5, storedName);
        }
        const auto parent = destZip.getParentDirectory();
        if (!parent.isDirectory() && !parent.createDirectory().wasOk())
            return false;
        juce::TemporaryFile tmp(destZip);
        {
            auto out = tmp.getFile().createOutputStream();
            if (out == nullptr)
                return false;
            if (!builder.writeToStream(*out, nullptr))
                return false;
            out->flush();
            if (out->getStatus().failed())
                return false;
        }
        return tmp.overwriteTargetFileWithTemporary();
    }

    static bool extractZipToFolder(const juce::File &zipFile, const juce::File &destFolder,
                                   std::vector<juce::File> &outExtracted,
                                   const juce::String &extFilterCsv = {})
    {
        static constexpr int kMaxEntries = 4096;
        static constexpr int64_t kMaxEntryBytes = 16LL * 1024LL * 1024LL;
        static constexpr int64_t kMaxTotalBytes = 64LL * 1024LL * 1024LL;
        if (!zipFile.existsAsFile() || destFolder == juce::File())
            return false;
        juce::ZipFile zip(zipFile);
        const int numEntries = zip.getNumEntries();
        if (numEntries <= 0 || numEntries > kMaxEntries)
            return false;
        if (!destFolder.isDirectory() && !destFolder.createDirectory().wasOk())
            return false;
        const auto allowedExts = parseExtensionList(extFilterCsv);
        std::set<juce::String> usedNames;
        int64_t totalExtracted = 0;
        for (int i = 0; i < numEntries && totalExtracted < kMaxTotalBytes; ++i) {
            const auto *entry = zip.getEntry(i);
            if (entry == nullptr || entry->isSymbolicLink)
                continue;
            if (entry->uncompressedSize < 0 || entry->uncompressedSize > kMaxEntryBytes)
                continue;
            if (entry->uncompressedSize > kMaxTotalBytes - totalExtracted)
                continue;
            const auto legalLeaf = sanitizeZipLeafName(entry->filename);
            if (legalLeaf.isEmpty())
                continue;
            if (!allowedExts.isEmpty() && !fileMatchesExtensions(legalLeaf, allowedExts))
                continue;
            const auto finalLeaf = makeUniqueLeafName(legalLeaf, usedNames);
            if (finalLeaf.isEmpty())
                continue;
            const auto target = destFolder.getChildFile(finalLeaf);
            if (!target.isAChildOf(destFolder) || target.getParentDirectory() != destFolder)
                continue;
            if (target.isDirectory() || target.isSymbolicLink())
                continue;
            auto in = std::unique_ptr<juce::InputStream>(zip.createStreamForEntry(i));
            if (in == nullptr)
                continue;
            const int64_t allowedBytes = std::min(kMaxEntryBytes, kMaxTotalBytes - totalExtracted);
            juce::MemoryBlock mb;
            in->readIntoMemoryBlock(mb, static_cast<juce::pointer_sized_int>(allowedBytes + 1));
            if (static_cast<int64_t>(mb.getSize()) > allowedBytes)
                continue;
            if (target.replaceWithData(mb.getData(), mb.getSize())) {
                totalExtracted += static_cast<int64_t>(mb.getSize());
                outExtracted.push_back(target);
            }
        }
        return !outExtracted.empty();
    }

    // Standard VST2 .fxp (FPCh) opaque chunk export / import helpers.
    static bool writeFxpChunk(const juce::File &destFile, uint32_t pluginIdFourCC,
                              const juce::String &programName, const juce::MemoryBlock &chunk)
    {
        if (destFile == juce::File()
            || chunk.getSize() > static_cast<size_t>(std::numeric_limits<uint32_t>::max() - 52u)) {
            return false;
        }
        juce::MemoryOutputStream out;
        auto writeBE32 = [&](uint32_t v) { out.writeIntBigEndian(static_cast<int>(v)); };
        const uint32_t chunkSize = static_cast<uint32_t>(chunk.getSize());
        const uint32_t bodySize = 48u + 4u + chunkSize;
        writeBE32(0x43636E4Bu); // 'CcnK'
        writeBE32(bodySize);
        writeBE32(0x46504368u); // 'FPCh'
        writeBE32(1u);          // format version
        writeBE32(pluginIdFourCC);
        writeBE32(1u);          // fxVersion
        writeBE32(1u);          // numParams
        char prgName[28]{};
        programName.copyToUTF8(prgName, sizeof(prgName));
        out.write(prgName, 28);
        writeBE32(chunkSize);
        if (chunkSize > 0)
            out.write(chunk.getData(), chunkSize);
        const auto parent = destFile.getParentDirectory();
        if (!parent.isDirectory() && !parent.createDirectory().wasOk())
            return false;
        return destFile.replaceWithData(out.getData(), out.getDataSize());
    }

    static bool readFxpChunk(const juce::File &srcFile, juce::String &outName, juce::MemoryBlock &outChunk)
    {
        static constexpr int64_t kMaxFxpBytes = 64LL * 1024LL * 1024LL;
        if (!srcFile.existsAsFile() || srcFile.getSize() < 60 || srcFile.getSize() > kMaxFxpBytes)
            return false;
        juce::MemoryBlock raw;
        if (!srcFile.loadFileAsData(raw) || raw.getSize() < 60 || static_cast<int64_t>(raw.getSize()) > kMaxFxpBytes)
            return false;
        juce::MemoryInputStream in(raw, false);
        const uint32_t magic = static_cast<uint32_t>(in.readIntBigEndian());
        (void)in.readIntBigEndian(); // byteSize
        const uint32_t fxMagic = static_cast<uint32_t>(in.readIntBigEndian());
        if (magic != 0x43636E4Bu || fxMagic != 0x46504368u)
            return false;
        (void)in.readIntBigEndian(); // version
        (void)in.readIntBigEndian(); // fxID
        (void)in.readIntBigEndian(); // fxVersion
        (void)in.readIntBigEndian(); // numParams
        char prgName[29]{};
        in.read(prgName, 28);
        outName = juce::String::fromUTF8(prgName).trim();
        const uint32_t chunkSize = static_cast<uint32_t>(in.readIntBigEndian());
        if (chunkSize == 0 || static_cast<int64_t>(chunkSize) > kMaxFxpBytes
            || static_cast<int64_t>(chunkSize) > in.getNumBytesRemaining()) {
            return false;
        }
        outChunk.setSize(chunkSize);
        return in.read(outChunk.getData(), static_cast<int>(chunkSize)) == static_cast<int>(chunkSize);
    }

    // Legacy Yamaha An1xEdit (.an1) file parser: extracts embedded Yamaha 0xF0..0xF7 SysEx voice dumps.
    static bool extractAn1SysexMessages(const uint8_t *data, size_t len,
                                        std::vector<std::vector<uint8_t>> &outMessages)
    {
        outMessages.clear();
        if (data == nullptr || len < 16)
            return false;
        size_t i = 0;
        while (i < len) {
            if (data[i] != 0xF0) {
                ++i;
                continue;
            }
            size_t j = i + 1;
            while (j < len && data[j] != 0xF7 && (data[j] & 0x80u) == 0)
                ++j;
            if (j < len && data[j] == 0xF7 && (j - i + 1) >= 8) {
                outMessages.emplace_back(data + i, data + j + 1);
                i = j + 1;
                continue;
            }
            ++i;
        }
        return !outMessages.empty();
    }

    // Lock-respecting Smart Mutate / Randomize over APVTS parameters.
    template <typename IsLockedFn, typename SkipParamFn>
    static void mutateApvtsParameters(juce::AudioProcessorValueTreeState &apvts,
                                      float amount01,
                                      IsLockedFn &&isLocked,
                                      SkipParamFn &&shouldSkip,
                                      uint32_t seed = 0)
    {
        std::mt19937 rng(seed != 0 ? seed : std::random_device{}());
        std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
        std::uniform_real_distribution<float> full(0.0f, 1.0f);
        const float amt = std::clamp(amount01, 0.01f, 1.0f);

        for (auto *param : apvts.processor.getParameters()) {
            auto *ranged = dynamic_cast<juce::RangedAudioParameter *>(param);
            if (ranged == nullptr)
                continue;
            if (isLocked(ranged->paramID) || shouldSkip(ranged->paramID))
                continue;
            const float cur = ranged->getValue();
            const float next = (amt >= 0.99f)
                                   ? full(rng)
                                   : std::clamp(cur + uni(rng) * amt, 0.0f, 1.0f);
            ranged->beginChangeGesture();
            ranged->setValueNotifyingHost(next);
            ranged->endChangeGesture();
        }
    }

    bool loadDatabase()
    {
        const auto file = databaseFile();
        juce::String text;
        {
            juce::InterProcessLock lock(lockNameFor(file));
            if (!lock.enter(250))
                return false;
            if (!file.existsAsFile())
                return false;
            text = file.loadFileAsString();
        }

        const auto parsed = juce::JSON::parse(text);
        auto *root = parsed.getDynamicObject();
        if (root == nullptr)
            return false;

        bankOrder_.clear();
        if (auto *arr = root->getProperty("bankOrder").getArray()) {
            for (const auto &v : *arr)
                bankOrder_.add(v.toString());
        }

        recents_.clear();
        if (auto *arr = root->getProperty("recents").getArray()) {
            for (const auto &v : *arr)
                recents_.add(v.toString());
        }

        defaultPatchUri_ = root->getProperty("defaultPatchUri").toString();

        overlays_.clear();
        if (auto *metaObj = root->getProperty("patchMeta").getDynamicObject()) {
            for (const auto &kv : metaObj->getProperties()) {
                auto *item = kv.value.getDynamicObject();
                if (item == nullptr)
                    continue;
                PatchMetaOverlay ov;
                ov.customCategory = item->getProperty("category").toString();
                ov.author = item->getProperty("author").toString();
                ov.notes = item->getProperty("notes").toString();
                ov.favorite = static_cast<bool>(item->getProperty("favorite"));
                if (auto *tags = item->getProperty("tags").getArray()) {
                    for (const auto &t : *tags)
                        ov.tags.add(t.toString());
                }
                overlays_[kv.name.toString()] = std::move(ov);
            }
        }

        playlists_.clear();
        if (auto *plArr = root->getProperty("playlists").getArray()) {
            for (const auto &v : *plArr) {
                auto *plObj = v.getDynamicObject();
                if (plObj == nullptr)
                    continue;
                Playlist pl;
                pl.id = plObj->getProperty("id").toString();
                pl.name = plObj->getProperty("name").toString();
                if (auto *entArr = plObj->getProperty("entries").getArray()) {
                    for (const auto &ev : *entArr) {
                        auto *eObj = ev.getDynamicObject();
                        if (eObj == nullptr)
                            continue;
                        const int rawPc = eObj->hasProperty("pc") ? static_cast<int>(eObj->getProperty("pc")) : -1;
                        pl.entries.push_back({
                            eObj->getProperty("uri").toString(),
                            (rawPc >= 0 && rawPc <= 127) ? rawPc : -1
                        });
                    }
                }
                playlists_.push_back(std::move(pl));
            }
        }

        savedCartridgePaths_.clear();
        if (auto *cartObj = root->getProperty("cartridges").getDynamicObject()) {
            for (const auto &kv : cartObj->getProperties())
                savedCartridgePaths_[kv.name.toString()] = kv.value.toString();
        }

        externalSources_.clear();
        if (auto *srcArr = root->getProperty("externalSources").getArray()) {
            for (const auto &v : *srcArr) {
                auto *sObj = v.getDynamicObject();
                if (sObj == nullptr)
                    continue;
                ExternalSource src;
                src.id = sObj->getProperty("id").toString();
                src.path = sObj->getProperty("path").toString();
                if (src.id.isEmpty() || src.path.isEmpty())
                    continue;
                src.isFile = static_cast<bool>(sObj->getProperty("isFile"));
                src.enabled = sObj->hasProperty("enabled") ? static_cast<bool>(sObj->getProperty("enabled")) : true;
                externalSources_.push_back(std::move(src));
            }
        }

        midiBankAssignments_.clear();
        if (auto *mbArr = root->getProperty("midiBankAssignments").getArray()) {
            for (const auto &v : *mbArr) {
                auto *mObj = v.getDynamicObject();
                if (mObj == nullptr)
                    continue;
                const int msb = static_cast<int>(mObj->getProperty("msb"));
                const int lsb = static_cast<int>(mObj->getProperty("lsb"));
                const auto bid = mObj->getProperty("bankId").toString();
                if (msb >= 0 && msb <= 127 && lsb >= 0 && lsb <= 127 && bid.isNotEmpty())
                    midiBankAssignments_.push_back({msb, lsb, bid});
            }
        }

        applyPersistedBankOrder();
        return true;
    }

    bool saveDatabase() const
    {
        auto root = new juce::DynamicObject();
        root->setProperty("version", 2);
        root->setProperty("defaultPatchUri", defaultPatchUri_);

        juce::Array<juce::var> orderArr;
        for (const auto &id : bankOrder_)
            orderArr.add(id);
        root->setProperty("bankOrder", orderArr);

        juce::Array<juce::var> recArr;
        for (const auto &u : recents_)
            recArr.add(u);
        root->setProperty("recents", recArr);

        auto metaObj = new juce::DynamicObject();
        for (const auto &kv : overlays_) {
            const auto &m = kv.second;
            if (!m.favorite && m.customCategory.isEmpty() && m.author.isEmpty() && m.notes.isEmpty() && m.tags.isEmpty())
                continue;
            auto item = new juce::DynamicObject();
            if (m.favorite) item->setProperty("favorite", true);
            if (m.customCategory.isNotEmpty()) item->setProperty("category", m.customCategory);
            if (m.author.isNotEmpty()) item->setProperty("author", m.author);
            if (m.notes.isNotEmpty()) item->setProperty("notes", m.notes);
            if (!m.tags.isEmpty()) {
                juce::Array<juce::var> tArr;
                for (const auto &t : m.tags) tArr.add(t);
                item->setProperty("tags", tArr);
            }
            metaObj->setProperty(kv.first, juce::var(item));
        }
        root->setProperty("patchMeta", juce::var(metaObj));

        juce::Array<juce::var> plArr;
        for (const auto &pl : playlists_) {
            auto plObj = new juce::DynamicObject();
            plObj->setProperty("id", pl.id);
            plObj->setProperty("name", pl.name);
            juce::Array<juce::var> entArr;
            for (const auto &e : pl.entries) {
                auto eObj = new juce::DynamicObject();
                eObj->setProperty("uri", e.patchUri);
                eObj->setProperty("pc", e.programChangeSlot);
                entArr.add(juce::var(eObj));
            }
            plObj->setProperty("entries", entArr);
            plArr.add(juce::var(plObj));
        }
        root->setProperty("playlists", plArr);

        auto cartObj = new juce::DynamicObject();
        for (const auto &kv : savedCartridgePaths_)
            cartObj->setProperty(kv.first, kv.second);
        root->setProperty("cartridges", juce::var(cartObj));

        juce::Array<juce::var> srcArr;
        for (const auto &s : externalSources_) {
            auto sObj = new juce::DynamicObject();
            sObj->setProperty("id", s.id);
            sObj->setProperty("path", s.path);
            sObj->setProperty("isFile", s.isFile);
            sObj->setProperty("enabled", s.enabled);
            srcArr.add(juce::var(sObj));
        }
        root->setProperty("externalSources", srcArr);

        juce::Array<juce::var> mbArr;
        for (const auto &m : midiBankAssignments_) {
            auto mObj = new juce::DynamicObject();
            mObj->setProperty("msb", m.msb);
            mObj->setProperty("lsb", m.lsb);
            mObj->setProperty("bankId", m.bankId);
            mbArr.add(juce::var(mObj));
        }
        root->setProperty("midiBankAssignments", mbArr);

        const juce::String jsonText = juce::JSON::toString(juce::var(root), false);
        const auto file = databaseFile();
        if (file == juce::File())
            return false;
        const auto parent = file.getParentDirectory();
        if (!parent.isDirectory() && !parent.createDirectory().wasOk())
            return false;

        juce::InterProcessLock lock(lockNameFor(file));
        if (!lock.enter(250))
            return false;
        juce::TemporaryFile tmp(file);
        if (!tmp.getFile().replaceWithText(jsonText))
            return false;
        return tmp.overwriteTargetFileWithTemporary();
    }

private:
    static juce::StringArray parseExtensionList(const juce::String &csv)
    {
        juce::StringArray out;
        auto tokens = juce::StringArray::fromTokens(csv, ";,", "");
        for (auto tok : tokens) {
            tok = tok.trim().toLowerCase();
            if (tok.startsWith("*"))
                tok = tok.substring(1);
            if (tok.isNotEmpty() && !tok.startsWith("."))
                tok = "." + tok;
            if (tok.length() > 1 && !out.contains(tok))
                out.add(tok);
        }
        return out;
    }

    static bool fileMatchesExtensions(const juce::String &fileName, const juce::StringArray &exts)
    {
        const auto lc = fileName.toLowerCase();
        for (const auto &ext : exts) {
            if (lc.endsWith(ext))
                return true;
        }
        return false;
    }

    static juce::String sanitizeZipLeafName(const juce::String &entryPath)
    {
        if (entryPath.isEmpty() || entryPath.endsWithChar('/') || entryPath.endsWithChar('\\'))
            return {};
        if (entryPath.startsWithChar('/') || entryPath.startsWithChar('\\') || entryPath.containsChar(':'))
            return {};
        const auto parts = juce::StringArray::fromTokens(entryPath, "/\\", "");
        if (parts.isEmpty() || parts[0].equalsIgnoreCase("__MACOSX"))
            return {};
        juce::String rawLeaf;
        for (const auto &seg : parts) {
            if (seg == "..")
                return {};
            if (seg.isNotEmpty())
                rawLeaf = seg;
        }
        const auto legalLeaf = juce::File::createLegalFileName(rawLeaf).trim();
        if (legalLeaf.isEmpty() || legalLeaf == "." || legalLeaf == ".." || legalLeaf.startsWith("._"))
            return {};
        return legalLeaf;
    }

    static juce::String makeUniqueLeafName(const juce::String &leaf, std::set<juce::String> &usedLower)
    {
        if (leaf.isEmpty())
            return {};
        if (usedLower.insert(leaf.toLowerCase()).second)
            return leaf;
        const auto f = juce::File::createFileWithoutCheckingPath(leaf);
        const auto stem = f.getFileNameWithoutExtension();
        const auto ext = f.getFileExtension();
        for (int suffix = 2; suffix < 10000; ++suffix) {
            const auto candidate = stem + "_" + juce::String(suffix) + ext;
            if (usedLower.insert(candidate.toLowerCase()).second)
                return candidate;
        }
        return {};
    }

    static juce::String lockNameFor(const juce::File &f)
    {
        return "OpenAMSuite_PatchDB_" + juce::String::toHexString(
                   static_cast<juce::int64>(f.getFullPathName().hashCode64()));
    }

    void applyPersistedBankOrder()
    {
        if (bankOrder_.isEmpty() || banks_.size() < 2)
            return;
        std::stable_sort(banks_.begin(), banks_.end(), [this](const BankRecord &a, const BankRecord &b) {
            const int ia = bankOrder_.indexOf(a.id);
            const int ib = bankOrder_.indexOf(b.id);
            if (ia >= 0 && ib >= 0) return ia < ib;
            if (ia >= 0) return true;
            if (ib >= 0) return false;
            return a.originalIndex < b.originalIndex;
        });
    }

    juce::String pluginName_;
    juce::File dbFile_;
    std::vector<BankRecord> banks_;
    juce::StringArray bankOrder_;
    juce::StringArray recents_;
    juce::String defaultPatchUri_;
    std::map<juce::String, PatchMetaOverlay> overlays_;
    std::vector<Playlist> playlists_;
    std::vector<CartridgeSlot> cartridges_;
    std::map<juce::String, juce::String> savedCartridgePaths_;
    std::vector<ExternalSource> externalSources_;
    std::vector<MidiBankAssignment> midiBankAssignments_;
};

} // namespace suite
