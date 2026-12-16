/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "ExtendedSettings.h"
#include <juce_core/juce_core.h>
#include <algorithm>
#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <string>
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
        if (lc.isEmpty() || lc == "no cat" || lc == "none" || lc == "other")
            return {};
        if (lc.contains("bass") || lc.startsWith("ba ") || lc.startsWith("bs ")) return "Bass";
        if (lc.contains("lead") || lc.contains("solo") || lc.startsWith("ld ")) return "Lead";
        if (lc.contains("pad") || lc.contains("atmos") || lc.contains("sweep") || lc.startsWith("pd ")) return "Pad";
        if (lc.contains("key") || lc.contains("piano") || lc.contains("organ") || lc.contains("clav") || lc.contains("ep")
            || lc.startsWith("ky ") || lc.startsWith("or ") || lc.startsWith("pi "))
            return "Keys";
        if (lc.contains("pluck") || lc.contains("guitar") || lc.contains("harp") || lc.contains("bell") || lc.contains("mallet")
            || lc.startsWith("pl ") || lc.startsWith("gt ") || lc.startsWith("bl "))
            return "Pluck";
        if (lc.contains("brass") || lc.contains("horn") || lc.contains("wood") || lc.contains("reed") || lc.contains("wind")
            || lc.startsWith("br "))
            return "Brass";
        if (lc.contains("string") || lc.contains("choir") || lc.contains("vox") || lc.contains("orch") || lc.startsWith("st "))
            return "Strings";
        if (lc.contains("arp") || lc.contains("seq") || lc.contains("rhythm") || lc.contains("pulse")
            || lc.startsWith("ar ") || lc.startsWith("sq "))
            return "Arp/Seq";
        if (lc.contains("fx") || lc.contains("sfx") || lc.contains("noise") || lc.contains("hit"))
            return "FX";
        if (lc.contains("kit")) return "Kit";
        if (lc.contains("drum") || lc.contains("perc") || lc.contains("kick") || lc.contains("clap")
            || lc.contains("hat") || lc.contains("snare") || lc.contains("tom") || lc.startsWith("dr "))
            return "Percussion/Drum";
        return {};
    };
    const auto byCat = classify(nativeCat);
    if (byCat.isNotEmpty())
        return byCat;
    const auto byName = classify(patchName);
    return byName.isNotEmpty() ? byName : juce::String("Init/Other");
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
};

// Non-destructive delta database + full bank/cartridge/playlist manager.
// Raw .syx/.mid/.prm/ROM files remain untouched on disk; all favorites, tags, author/notes,
// bank drag-reorder, playlists, recents, and default patch are persisted in patch-db.json.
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

    void setBanks(std::vector<BankRecord> banks)
    {
        banks_ = std::move(banks);
        applyPersistedBankOrder();
    }

    const std::vector<BankRecord> &banks() const noexcept { return banks_; }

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

    void recordRecent(const juce::String &uri)
    {
        if (uri.isEmpty())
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

    // Playlists / Stage Setlists
    const std::vector<Playlist> &playlists() const noexcept { return playlists_; }

    juce::String createPlaylist(const juce::String &name)
    {
        Playlist pl;
        pl.id = "pl_" + juce::String::toHexString(static_cast<juce::int64>(
                    fnv1a64(name.toRawUTF8(), name.getNumBytesAsUTF8()) ^ static_cast<uint64_t>(playlists_.size() + 1)));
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

    // Multi-axis search, category, tag, favorites, recents, playlist, and hash-deduplication filter.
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

        for (const auto &p : candidates) {
            const auto meta = metadataFor(p.uri);
            if (f.favoritesOnly && !meta.favorite)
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
                bool matchTag = false;
                for (const auto &t : meta.tags) {
                    if (t.toLowerCase().contains(needle)) {
                        matchTag = true;
                        break;
                    }
                }
                if (!matchName && !matchCat && !matchAuthor && !matchNotes && !matchTag)
                    continue;
            }

            if (f.hideDuplicates && p.contentHash != 0) {
                if (!seenHashes.insert(p.contentHash).second)
                    continue;
            }
            results.push_back(p);
        }
        return results;
    }

    // Portable .zip pack export / import (using JUCE built-in ZipFile / ZipFile::Builder).
    static bool exportFilesToZip(const juce::File &destZip, const std::vector<juce::File> &files)
    {
        juce::ZipFile::Builder builder;
        for (const auto &f : files) {
            if (f.existsAsFile())
                builder.addFile(f, 5, f.getFileName());
        }
        destZip.getParentDirectory().createDirectory();
        juce::TemporaryFile tmp(destZip);
        {
            auto out = tmp.getFile().createOutputStream();
            if (out == nullptr)
                return false;
            if (!builder.writeToStream(*out, nullptr))
                return false;
        }
        return tmp.overwriteTargetFileWithTemporary();
    }

    static bool extractZipToFolder(const juce::File &zipFile, const juce::File &destFolder,
                                   std::vector<juce::File> &outExtracted)
    {
        juce::ZipFile zip(zipFile);
        if (zip.getNumEntries() <= 0)
            return false;
        destFolder.createDirectory();
        for (int i = 0; i < zip.getNumEntries(); ++i) {
            const auto *entry = zip.getEntry(i);
            if (entry == nullptr || entry->filename.endsWithChar('/') || entry->filename.endsWithChar('\\'))
                continue;
            const auto leafName = juce::File::createLegalFileName(juce::File(entry->filename).getFileName());
            if (leafName.isEmpty() || leafName.startsWith("._"))
                continue;
            const auto target = destFolder.getChildFile(leafName);
            if (auto in = std::unique_ptr<juce::InputStream>(zip.createStreamForEntry(i))) {
                juce::MemoryBlock mb;
                in->readIntoMemoryBlock(mb);
                if (target.replaceWithData(mb.getData(), mb.getSize()))
                    outExtracted.push_back(target);
            }
        }
        return !outExtracted.empty();
    }

    // Standard VST2 .fxp (FPCh) opaque chunk export / import helpers.
    static bool writeFxpChunk(const juce::File &destFile, uint32_t pluginIdFourCC,
                              const juce::String &programName, const juce::MemoryBlock &chunk)
    {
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
        destFile.getParentDirectory().createDirectory();
        return destFile.replaceWithData(out.getData(), out.getDataSize());
    }

    static bool readFxpChunk(const juce::File &srcFile, juce::String &outName, juce::MemoryBlock &outChunk)
    {
        juce::MemoryBlock raw;
        if (!srcFile.loadFileAsData(raw) || raw.getSize() < 60)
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
        if (chunkSize == 0 || static_cast<int64_t>(chunkSize) > in.getNumBytesRemaining())
            return false;
        outChunk.setSize(chunkSize);
        in.read(outChunk.getData(), static_cast<int>(chunkSize));
        return true;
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
    // amount01: 0.10 = Subtle, 0.25 = Medium, 1.0 = Full.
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
                        pl.entries.push_back({
                            eObj->getProperty("uri").toString(),
                            static_cast<int>(eObj->getProperty("pc"))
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

        applyPersistedBankOrder();
        return true;
    }

    bool saveDatabase() const
    {
        auto root = new juce::DynamicObject();
        root->setProperty("version", 1);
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

        const juce::String jsonText = juce::JSON::toString(juce::var(root), false);
        const auto file = databaseFile();
        file.getParentDirectory().createDirectory();

        juce::InterProcessLock lock(lockNameFor(file));
        if (!lock.enter(250))
            return false;
        juce::TemporaryFile tmp(file);
        if (!tmp.getFile().replaceWithText(jsonText))
            return false;
        return tmp.overwriteTargetFileWithTemporary();
    }

private:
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
};

} // namespace suite
