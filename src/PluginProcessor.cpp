#include "PluginProcessor.h"
#include "BinaryData.h"
#include "PluginEditor.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstring>
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif
#include <memory>

namespace {

// Mapping from APVTS parameter ID -> Tauntek MIDI CC # (from sx240ccmap.pdf) & Upper NVRAM offset
struct CcParamDef {
    const char* id;
    const char* name;
    const char* group;
    uint8_t cc;
    int maxVal;
    int defVal;
    uint8_t nvramOffset;
    uint8_t bitMask; // 0 = direct 0..99 byte; non-zero = flag bit inside nvramOffset
};

constexpr CcParamDef kCcParams[] = {
    { "vcf_cutoff",   "VCF Cutoff",     "vcf", 74, 99, 55, 0x10, 0x00 },
    { "vcf_res",      "VCF Resonance",  "vcf", 71, 99, 10, 0x11, 0x00 },
    { "vcf_eg_amt",   "VCF EG Amt",     "vcf", 24, 99, 40, 0x14, 0x00 },
    { "vcf_kcv",      "VCF KCV",        "vcf", 25, 99, 25, 0x12, 0x00 },
    { "vcf_lfo",      "VCF LFO Amt",    "vcf", 26, 99, 0,  0x13, 0x00 },
    { "vcf_atk",      "VCF Attack",     "vcf", 28, 99, 10, 0x18, 0x00 },
    { "vcf_dec",      "VCF Decay",      "vcf", 29, 99, 45, 0x19, 0x00 },
    { "vcf_sus",      "VCF Sustain",    "vcf", 30, 99, 50, 0x1A, 0x00 },
    { "vcf_rel",      "VCF Release",    "vcf", 31, 99, 45, 0x1B, 0x00 },
    { "vca_amt",      "VCA EG Amt",     "vca", 32, 99, 50, 0x15, 0x00 },
    { "vca_atk",      "VCA Attack",     "vca", 73, 99, 5,  0x1C, 0x00 },
    { "vca_dec",      "VCA Decay",      "vca", 33, 99, 75, 0x1D, 0x00 },
    { "vca_sus",      "VCA Sustain",    "vca", 34, 99, 80, 0x1E, 0x00 },
    { "vca_rel",      "VCA Release",    "vca", 72, 99, 45, 0x1F, 0x00 },
    { "vca_lfo",      "VCA LFO Amt",    "vca", 92, 99, 0,  0x16, 0x00 },
    { "dco1_pw",      "DCO1 PW/PWM",    "osc", 16, 99, 50, 0x0C, 0x00 },
    { "dco2_coarse",  "DCO2 Coarse",    "osc", 18, 99, 49, 0x22, 0x00 },
    { "dco2_fine",    "DCO2 Fine",      "osc", 19, 99, 52, 0x23, 0x00 },
    { "noise",        "Noise Level",    "osc", 23, 99, 0,  0x0F, 0x00 },
    { "hpf",          "HPF Cutoff",     "mod", 42, 99, 0,  0x17, 0x00 },
    { "lfo_speed",    "LFO Speed",      "mod", 35, 99, 60, 0x0E, 0x00 },
    { "lfo_delay",    "LFO Delay",      "mod", 36, 99, 0,  0x0D, 0x00 },
    { "dco_lfo",      "DCO LFO Amt",    "mod", 77, 99, 0,  0x0B, 0x00 },
    { "auto_bend",    "Auto Bend",      "mod", 41, 99, 0,  0x0A, 0x00 },
    { "porta_speed",  "Porta Speed",    "mod", 5,  99, 0,  0x09, 0x00 },
    { "ensemble",     "Ensemble On",    "mod", 43, 1,  1,  0x3F, 0x20 }
};

int readCcParamFromPatch(const CcParamDef& p, const std::array<uint8_t, 70>& upper) noexcept {
    if (p.bitMask != 0) return (upper[p.nvramOffset] & p.bitMask) != 0 ? 1 : 0;
    return std::clamp<int>(upper[p.nvramOffset], 0, p.maxVal);
}

void writeCcParamToPatch(const CcParamDef& p, float val, uint8_t upper[70]) noexcept {
    if (p.bitMask != 0) {
        if (val >= 0.5f) upper[p.nvramOffset] |= p.bitMask;
        else             upper[p.nvramOffset] &= uint8_t(~p.bitMask);
        return;
    }
    upper[p.nvramOffset] = uint8_t(std::clamp(int(std::lround(val)), 0, p.maxVal));
}

constexpr size_t kNumCcParams = sizeof(kCcParams) / sizeof(kCcParams[0]);
constexpr uint32_t kStateMagic = 0x53583234u; // 'SX24'
constexpr uint32_t kStateVersionV1 = 1u;
constexpr uint32_t kStateVersionV2 = 2u;
constexpr const char* kBundledBankId = "factory_alan_m_bank_a";
constexpr const char* kBundledBankName = "Alan M Bank A";
constexpr const char* kFactorySx240BankId = "factory_sx240";

constexpr const char* kUnisonParamIds[] = {
    suite::kParamUnisonOn,
    suite::kParamUnisonModel,
    suite::kParamUnisonVoices,
    suite::kParamUnisonDetune,
    suite::kParamUnisonSpread,
    suite::kParamUnisonBody,
    suite::kParamUnisonVintage
};

struct ByteSpan {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

ByteSpan bundledBankABytes() noexcept {
    if (BinaryData::Alan_M_SX240_Bank_A_syx == nullptr || BinaryData::Alan_M_SX240_Bank_A_syxSize <= 0) {
        return {};
    }
    return {
        reinterpret_cast<const uint8_t*>(BinaryData::Alan_M_SX240_Bank_A_syx),
        size_t(BinaryData::Alan_M_SX240_Bank_A_syxSize)
    };
}

juce::String nativeCategoryFromPrefix(const juce::String& rawName) {
    if (rawName.startsWith("BA")) return "Bass";
    if (rawName.startsWith("LD")) return "Lead";
    if (rawName.startsWith("PD")) return "Pad";
    if (rawName.startsWith("PL")) return "Pluck";
    if (rawName.startsWith("SY")) return "Synth";
    return {};
}

suite::BankRecord buildSysexBank(const juce::String& bankId, const juce::String& bankName,
                                 ByteSpan bytes, int bankIndex) {
    suite::BankRecord b;
    b.id = bankId;
    b.name = bankName;
    b.kind = suite::BankKind::Factory;
    b.readOnly = true;
    b.originalIndex = bankIndex;

    const size_t expectedSize = size_t(sx240::Sx240Board::kNumPatches) * sx240::Sx240Board::kPatchFrameBytes;
    if (bytes.data == nullptr || bytes.size < expectedSize) return b;

    b.patches.reserve(size_t(sx240::Sx240Board::kNumPatches));
    for (int p = 0; p < sx240::Sx240Board::kNumPatches; ++p) {
        const uint8_t* frame = bytes.data + size_t(p) * sx240::Sx240Board::kPatchFrameBytes;
        std::array<uint8_t, sx240::Sx240Board::kPatchBytes> patch70{};
        if (!sx240::Sx240Board::unpackPatchSysexFrame(frame, sx240::Sx240Board::kPatchFrameBytes, patch70.data())) {
            continue;
        }
        const char bankCh = char('A' + (p / 8));
        const int num = (p % 8) + 1;
        const juce::String rawName = juce::String(sx240::Sx240Board::decodePatchName(patch70.data())).trim();
        suite::PatchRecord r;
        r.uri = bankId + "::" + juce::String(p).paddedLeft('0', 2);
        r.bankId = b.id;
        r.bankIndex = bankIndex;
        r.slotIndex = p;
        r.name = juce::String::formatted("%c-%d ", bankCh, num) + (rawName.isNotEmpty() ? rawName : "INIT");
        r.nativeCategory = nativeCategoryFromPrefix(rawName);
        r.stdCategory = suite::mapNativeCategoryToStandard(r.nativeCategory, rawName);
        r.readOnly = true;
        r.contentHash = suite::fnv1a64(patch70.data(), patch70.size());
        b.patches.push_back(std::move(r));
    }
    return b;
}

template <size_t N>
void copyCStr(char (&dst)[N], const std::string& src) noexcept {
    const size_t n = std::min(N - 1, src.size());
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

uint8_t toTauntekCcValue(const CcParamDef& p, float v) noexcept {
    if (p.maxVal == 1) return (v >= 0.5f) ? 99 : 0;
    return uint8_t(std::clamp(int(std::lround(v)), 0, 99));
}

bool shouldPulseExtClock(double curPpq, double lastPpq, double ppqPerSample) noexcept {
    constexpr double kPpqn = 24.0;
    constexpr double kEps = 1e-9;
    const double curTicks = curPpq * kPpqn;
    if (lastPpq < 0.0 || curPpq < lastPpq) {
        const double frac = curTicks - std::floor(curTicks + kEps);
        return frac <= ppqPerSample * kPpqn * 1.5;
    }
    return std::floor(curTicks + kEps) > std::floor(lastPpq * kPpqn + kEps);
}

bool base64ToBytes(const juce::String& b64, std::vector<uint8_t>& out) {
    if (b64.isEmpty()) return false;
    juce::MemoryOutputStream mos;
    if (!juce::Base64::convertFromBase64(mos, b64)) return false;
    out.resize(mos.getDataSize());
    if (!out.empty()) std::memcpy(out.data(), mos.getData(), out.size());
    return true;
}

// replaceState skips a bool whose raw value (such as 0.6) rounds to the saved value.
void snapBoolParameters(juce::AudioProcessor& processor) {
    for (auto* p : processor.getParameters())
        if (p->isBoolean())
            p->setValue(p->getValue() < 0.5f ? 0.0f : 1.0f);
}

} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout OpenAmSx240Processor::createParameterLayout() {
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    auto pctFmt = [](float v, int) { return juce::String(juce::roundToInt(v * 100.0f)) + " %"; };
    auto pctParse = [](const juce::String& t) { return t.trim().getFloatValue() * 0.01f; };

    auto perfGrp = std::make_unique<juce::AudioProcessorParameterGroup>("perf", "Performance", "|");
    perfGrp->addChild(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{ "master_vol", 1 }, "Master Volume",
        juce::NormalisableRange<float>(0.0f, 1.25f, 0.01f), 0.85f,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction(pctFmt).withValueFromStringFunction(pctParse)));
    perfGrp->addChild(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{ "lower_vol", 1 }, "Lower Volume",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.35f,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction(pctFmt).withValueFromStringFunction(pctParse)));
    layout.add(std::move(perfGrp));

    auto oscGrp = std::make_unique<juce::AudioProcessorParameterGroup>("osc", "Oscillators", "|");
    auto vcfGrp = std::make_unique<juce::AudioProcessorParameterGroup>("vcf", "VCF & Envelope", "|");
    auto vcaGrp = std::make_unique<juce::AudioProcessorParameterGroup>("vca", "VCA & Envelope", "|");
    auto modGrp = std::make_unique<juce::AudioProcessorParameterGroup>("mod", "Modulation & FX", "|");

    for (const auto& p : kCcParams) {
        // The display shows these as offsets from 49.
        const bool offset = std::strncmp(p.id, "dco2_", 5) == 0;
        auto fmt = [maxV = p.maxVal, offset](int v, int) -> juce::String {
            if (maxV == 1) return v != 0 ? "On" : "Off";
            if (offset) return (v > 49 ? "+" : "") + juce::String(v - 49);
            return juce::String(v) + " / 99";
        };
        auto parse = [maxV = p.maxVal, offset](const juce::String& t) -> int {
            const auto s = t.trim();
            if (maxV == 1) {
                if (s.equalsIgnoreCase("On") || s.equalsIgnoreCase("True") || s == "1") return 1;
                if (s.equalsIgnoreCase("Off") || s.equalsIgnoreCase("False") || s == "0") return 0;
                return s.getIntValue() != 0 ? 1 : 0;
            }
            if (offset) return std::clamp(s.removeCharacters("+").getIntValue() + 49, 0, maxV);
            return std::clamp(s.upToFirstOccurrenceOf("/", false, false).trim().getIntValue(), 0, maxV);
        };
        auto attributes = juce::AudioParameterIntAttributes()
                              .withStringFromValueFunction(fmt)
                              .withValueFromStringFunction(parse);
        auto param = std::make_unique<juce::AudioParameterInt>(
            juce::ParameterID{ p.id, 1 }, p.name, 0, p.maxVal, p.defVal, attributes);
        if (std::strcmp(p.group, "osc") == 0) oscGrp->addChild(std::move(param));
        else if (std::strcmp(p.group, "vcf") == 0) vcfGrp->addChild(std::move(param));
        else if (std::strcmp(p.group, "vca") == 0) vcaGrp->addChild(std::move(param));
        else modGrp->addChild(std::move(param));
    }

    layout.add(std::move(oscGrp));
    layout.add(std::move(vcfGrp));
    layout.add(std::move(vcaGrp));
    layout.add(std::move(modGrp));
    layout.add(suite::createAnalogUnisonParamGroup());
    return layout;
}

OpenAmSx240Processor::OpenAmSx240Processor()
    : AudioProcessor(BusesProperties()
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Upper Voices", juce::AudioChannelSet::stereo(), false)
                         .withOutput("Lower Voices", juce::AudioChannelSet::stereo(), false)),
      apvts_(*this, nullptr, "SX240Params", createParameterLayout()),
      midiCc_(apvts_),
      patchManager_("OpenAM-SX240"),
      userBanksRoot_(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                         .getChildFile("OpenAM-SX240")
                         .getChildFile("UserBanks")) {

    activeMappedNote_.fill(-1);
    noteBoardOwner_.fill(-1);
    lastCc64_.fill(127);
    lastMidiPitchBend_.fill(8192);
    boards_[0] = &board_;
    analogs_[0] = &analog_;
    scratchSnap_ = std::make_unique<sx240::Sx240Board::MachineSnapshot>();
    for (int i = 0; i < kBoardCount - 1; ++i) {
        extraBoards_[size_t(i)] = std::make_unique<sx240::Sx240Board>();
        extraAnalogs_[size_t(i)] = std::make_unique<sx240::AnalogEngine>();
        boards_[size_t(i + 1)] = extraBoards_[size_t(i)].get();
        analogs_[size_t(i + 1)] = extraAnalogs_[size_t(i)].get();
    }
    extSettings_.loadDefaults("OpenAM-SX240");
    rtSettingsBuf_.publish(extSettings_.rt);
    unisonEnsemble_.prepare(48000.0);
    safetyLimiter_.prepare(48000.0);
    safetyLimiter_.setMode(suite::SafetyLimiter::effectiveMode(extSettings_.rt.limiterMode, extSettings_.rt.zeroLatencyMode));
    for (auto* an : analogs_)
        an->setVintageDrift(extSettings_.rt.vintageDrift);
    userBanksRoot_.createDirectory();
    userBanksRoot_.getChildFile("User").createDirectory();

    apvts_.addParameterListener("master_vol", this);
    apvts_.addParameterListener("lower_vol", this);
    ccRtEntries_[0] = midiCc_.findEntry("master_vol");
    ccRtEntries_[1] = midiCc_.findEntry("lower_vol");
    lastRtParams_[0].store(apvts_.getRawParameterValue("master_vol")->load(), std::memory_order_relaxed);
    lastRtParams_[1].store(apvts_.getRawParameterValue("lower_vol")->load(), std::memory_order_relaxed);
    for (size_t i = 0; i < kNumCcParams; ++i) {
        apvts_.addParameterListener(kCcParams[i].id, this);
        ccRtEntries_[2 + i] = midiCc_.findEntry(kCcParams[i].id);
        lastRtParams_[2 + i].store(apvts_.getRawParameterValue(kCcParams[i].id)->load(), std::memory_order_relaxed);
    }
    for (size_t i = 0; i < 7; ++i) {
        apvts_.addParameterListener(kUnisonParamIds[i], this);
        unisonCcEntries_[i] = midiCc_.findEntry(kUnisonParamIds[i]);
    }

    board_.setMidiOutCallback([this](uint8_t byte) {
        midiOutByteFifo_.push(byte);
    });

    autoDiscoverRomsAndPresets();
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        publishUiSnapshotLocked();
    }

    lastSavedBlock_ = capturePatchStateBlock();
    undo_.reset(lastSavedBlock_);
    abSlots_.captureCurrentIntoActive(lastSavedBlock_);
    rebuildPatchManagerBanks();
    lastSession_.initialize();
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr) {
        startTimerHz(5);
    }
}

OpenAmSx240Processor::~OpenAmSx240Processor() {
    stopTimer();
    lastSession_.shutdown();
    apvts_.removeParameterListener("master_vol", this);
    apvts_.removeParameterListener("lower_vol", this);
    for (const auto& p : kCcParams) {
        apvts_.removeParameterListener(p.id, this);
    }
    for (const char* uid : kUnisonParamIds) {
        apvts_.removeParameterListener(uid, this);
    }
}

void OpenAmSx240Processor::timerCallback() {
    // Sync hardware NVRAM edits / front-panel patch changes back to APVTS so PARAMS overlay stays live.
    {
        ActivePatchPod ap;
        {
            std::lock_guard<std::mutex> lock(activePatchReadMutex_);
            ap = activePatchBuf_.read();
        }
        if (ap.valid && ap.ccIdle && (!hasSyncedUpper_ || ap.upper != lastSyncedUpper_)) {
            const bool firstSync = !hasSyncedUpper_;
            const auto prevUpper = lastSyncedUpper_;
            lastSyncedUpper_ = ap.upper;
            hasSyncedUpper_ = true;

            auto suppress = lastSession_.suppressMarkingDirty();
            restoringState_.store(true, std::memory_order_release);
            for (size_t i = 0; i < kNumCcParams; ++i) {
                const auto& def = kCcParams[i];
                if (midiCc_.isLocked(def.id)) continue;
                const int nextVal = readCcParamFromPatch(def, ap.upper);
                const int prevVal = firstSync ? -1 : readCcParamFromPatch(def, prevUpper);
                if (!firstSync && nextVal == prevVal) continue;
                lastRtParams_[2 + i].store(float(nextVal), std::memory_order_relaxed);
                if (auto* p = apvts_.getParameter(def.id)) {
                    const int cur = int(std::lround(p->convertFrom0to1(p->getValue())));
                    if (cur != nextVal)
                        p->setValueNotifyingHost(p->convertTo0to1(float(nextVal)));
                }
            }
            restoringState_.store(false, std::memory_order_release);
        }
    }

    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint32_t v) {
        h ^= static_cast<uint64_t>(v);
        h *= 1099511628211ULL;
    };
    mix(static_cast<uint32_t>(currentProgram_.load(std::memory_order_relaxed)));
    for (size_t i = 0; i < 2 + kNumCcParams; ++i) {
        float fv = MidiCcMapping::valueForEntry(ccRtEntries_[i]);
        uint32_t bits = 0;
        std::memcpy(&bits, &fv, sizeof(bits));
        mix(bits);
    }
    const auto& pod = snapPodBuf_.read();
    for (uint8_t b : pod.panel.vfdHi) mix(b);
    for (uint8_t b : pod.panel.vfdLo) mix(b);
    if (h == lastUndoHash_)
        return;
    lastUndoHash_ = h;
    undo_.pushSnapshot(capturePatchStateBlock(), "panel");
}

void OpenAmSx240Processor::autoDiscoverRomsAndPresets() {
    std::lock_guard<std::mutex> lock(boardMutex_);

    std::vector<juce::File> searchDirs;
    auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    searchDirs.push_back(exeDir.getChildFile("roms"));
    searchDirs.push_back(exeDir);
    searchDirs.push_back(juce::File::getCurrentWorkingDirectory().getChildFile("roms"));
    searchDirs.push_back(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                             .getChildFile("OpenAM-SX240").getChildFile("roms"));
    auto downloads = juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("Downloads");
    searchDirs.push_back(downloads);

    auto findFirst = [&](const std::vector<juce::String>& names) -> juce::File {
        for (const auto& dir : searchDirs) {
            if (!dir.isDirectory()) continue;
            for (const auto& n : names) {
                auto f = dir.getChildFile(n);
                if (f.existsAsFile()) return f;
            }
        }
        return {};
    };

    // Seed NVRAM with the bundled bank on fresh boot; saved session or DAW state
    // applied afterward via setStateInformation() replaces NVRAM.
    const auto bundled = bundledBankABytes();
    const bool seededBundled = bundled.size > 0
                            && board_.loadSysexToNvram(bundled.data, bundled.size) > 0;
    factorySyxBytes_.clear();
    factorySyxName_.clear();
    if (const auto syx = findFirst({ "factpres.syx", "patches1.syx" }); syx.existsAsFile()) {
        juce::MemoryBlock mb;
        if (syx.loadFileAsData(mb) && mb.getSize() > 0) {
            const auto* raw = static_cast<const uint8_t*>(mb.getData());
            factorySyxBytes_.assign(raw, raw + mb.getSize());
            factorySyxName_ = syx.getFileName().toStdString();
            if (!seededBundled) {
                board_.loadSysexToNvram(factorySyxBytes_.data(), factorySyxBytes_.size());
            }
        }
    }
    if (auto seqSyx = findFirst({ "factseq.syx" }); seqSyx.existsAsFile()) {
        board_.loadSysexFileToNvram(seqSyx.getFullPathName().toStdString());
    }

    auto mstFile = findFirst({ "sx240mst.bin", "SX240MST.BIN" });
    auto slvFile = findFirst({ "sx240slv.bin", "SX240SLV.BIN" });
    auto stockFile = findFirst({ "sx240mst_stock.bin", "SX240MST_STOCK.BIN" });

    if (mstFile.existsAsFile()
        && sx240::Sx240Board::readEpromFile(mstFile.getFullPathName().toStdString(), 16384, tauntekMasterRom_)) {
        tauntekRomPath_ = mstFile.getFullPathName().toStdString();
    }
    if (stockFile.existsAsFile()
        && sx240::Sx240Board::readEpromFile(stockFile.getFullPathName().toStdString(), 16384, stockMasterRom_)) {
        stockRomPath_ = stockFile.getFullPathName().toStdString();
    }
    if (slvFile.existsAsFile()
        && sx240::Sx240Board::readEpromFile(slvFile.getFullPathName().toStdString(), 8192, slaveRom_)) {
        slaveRomPath_ = slvFile.getFullPathName().toStdString();
    }

    if (!tauntekMasterRom_.empty() && !slaveRom_.empty()) {
        activeFirmware_ = FirmwareVariant::Tauntek;
        board_.loadRoms(tauntekMasterRom_.data(), tauntekMasterRom_.size(),
                        slaveRom_.data(), slaveRom_.size());
        romSha256_ = suite::sha256Hex(tauntekMasterRom_.data(), tauntekMasterRom_.size());
        romCrc32_ = juce::String::formatted("0x%08X", suite::crc32(tauntekMasterRom_.data(), tauntekMasterRom_.size())).toStdString();
        statusText_ = "2x8031 TAUNTEK OK";
    } else if (!stockMasterRom_.empty() && !slaveRom_.empty()) {
        activeFirmware_ = FirmwareVariant::Stock;
        board_.loadRoms(stockMasterRom_.data(), stockMasterRom_.size(),
                        slaveRom_.data(), slaveRom_.size());
        romSha256_ = suite::sha256Hex(stockMasterRom_.data(), stockMasterRom_.size());
        romCrc32_ = juce::String::formatted("0x%08X", suite::crc32(stockMasterRom_.data(), stockMasterRom_.size())).toStdString();
        statusText_ = "2x8031 STOCK 1984";
    } else {
        statusText_ = "LOAD sx240mst.bin + sx240slv.bin";
    }
    syncExtraBoardsFromPrimaryLocked(true);
}

bool OpenAmSx240Processor::loadRomsFromFiles(const juce::File& masterFile, const juce::File& slaveFile,
                                             bool isStockMaster) {
    std::vector<uint8_t> m, s;
    if (masterFile.existsAsFile()) {
        if (!sx240::Sx240Board::readEpromFile(masterFile.getFullPathName().toStdString(), 16384, m))
            return false;
    }
    if (slaveFile.existsAsFile()) {
        if (!sx240::Sx240Board::readEpromFile(slaveFile.getFullPathName().toStdString(), 8192, s))
            return false;
    }

    std::lock_guard<std::mutex> lock(boardMutex_);
    if (!m.empty()) {
        if (isStockMaster) {
            stockMasterRom_ = m;
            stockRomPath_ = masterFile.getFullPathName().toStdString();
        } else {
            tauntekMasterRom_ = m;
            tauntekRomPath_ = masterFile.getFullPathName().toStdString();
        }
    }
    if (!s.empty()) {
        slaveRom_ = s;
        slaveRomPath_ = slaveFile.getFullPathName().toStdString();
    }

    const auto& useM = (isStockMaster && !stockMasterRom_.empty()) ? stockMasterRom_
                     : (!tauntekMasterRom_.empty() ? tauntekMasterRom_ : stockMasterRom_);
    if (!useM.empty() && !slaveRom_.empty()) {
        activeFirmware_ = (isStockMaster || tauntekMasterRom_.empty())
                        ? FirmwareVariant::Stock : FirmwareVariant::Tauntek;
        board_.loadRoms(useM.data(), useM.size(), slaveRom_.data(), slaveRom_.size());
        analog_.reset();
        clearKeyTrackingLocked();
        syncExtraBoardsFromPrimaryLocked(true);
        romSha256_ = suite::sha256Hex(useM.data(), useM.size());
        romCrc32_ = juce::String::formatted("0x%08X", suite::crc32(useM.data(), useM.size())).toStdString();
        statusText_ = (activeFirmware_ == FirmwareVariant::Tauntek)
                    ? "2x8031 TAUNTEK OK" : "2x8031 STOCK 1984";
        publishUiSnapshotLocked();
        return true;
    }
    return false;
}

bool OpenAmSx240Processor::loadSysexFile(const juce::File& syxFile) {
    if (!syxFile.existsAsFile()) return false;
    std::unique_lock<std::mutex> lock(boardMutex_);
    bool ok = board_.loadSysexFileToNvram(syxFile.getFullPathName().toStdString());
    if (ok) {
        if (board_.isReady()) board_.reset(false);
        clearKeyTrackingLocked();
        syncExtraBoardsFromPrimaryLocked(false);
        statusText_ = "LOADED SYSEX: " + syxFile.getFileName().toStdString();
        publishUiSnapshotLocked();
        lock.unlock();
        rebuildPatchManagerBanks();
        updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
        lastSession_.markDirty();
    }
    return ok;
}

bool OpenAmSx240Processor::savePatchesSysexFile(const juce::File& outFile) {
    std::vector<uint8_t> syx;
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        syx = board_.exportPatchesSysex();
    }
    if (syx.empty()) return false;
    return outFile.replaceWithData(syx.data(), syx.size());
}

void OpenAmSx240Processor::parameterChanged(const juce::String&, float) {
    if (restoringState_.load(std::memory_order_acquire))
        return;
    patchDirty_.store(true, std::memory_order_relaxed);
}

void OpenAmSx240Processor::applyModWheelLocked(float val) {
    modWheel_ = std::clamp(val, 0.0f, 1.0f);
    const bool engage = modWheel_ > 0.10f;
    if (engage != modWheelEngagedLfo_) {
        modWheelEngagedLfo_ = engage;
        for (auto* brd : boards_)
            brd->setPanelButton(2, 7, engage);
    }
}

bool OpenAmSx240Processor::pushUiCmd(const UiCmd& cmd) {
    std::lock_guard<std::mutex> lock(uiCmdPushMutex_);
    if (uiCmdFifo_.push(cmd)) return true;
    // The queue fills while the host skips processBlock. Drain it so a key-up is not dropped.
    std::lock_guard<std::mutex> boardLock(boardMutex_);
    drainUiCommandsLocked();
    return uiCmdFifo_.push(cmd);
}

void OpenAmSx240Processor::clearCcQueueLocked() noexcept {
    ccHead_ = ccTail_ = ccCount_ = 0;
    ccCooldownUs_ = 0;
}

void OpenAmSx240Processor::enqueuePacedCcLocked(uint8_t cc, uint8_t value, uint8_t channel) {
    const uint8_t status = uint8_t(0xB0 | (channel & 0x0F));
    for (size_t i = 0; i < ccCount_; ++i) {
        auto& q = ccRing_[(ccHead_ + i) % kCcCap];
        if (q.status == status && q.cc == cc) {
            q.val = value;
            return;
        }
    }
    if (ccCount_ == kCcCap) {
        ccHead_ = (ccHead_ + 1) % kCcCap;
        --ccCount_;
    }
    ccRing_[ccTail_] = { status, cc, value };
    ccTail_ = (ccTail_ + 1) % kCcCap;
    ++ccCount_;
}

void OpenAmSx240Processor::pushButtonStepLocked(const ButtonStep& step) {
    if (btnSeqCount_ == kBtnCap) {
        btnSeqHead_ = (btnSeqHead_ + 1) % kBtnCap;
        --btnSeqCount_;
    }
    btnSeqRing_[btnSeqTail_] = step;
    btnSeqTail_ = (btnSeqTail_ + 1) % kBtnCap;
    ++btnSeqCount_;
}

void OpenAmSx240Processor::releaseButtonSeqLocked() {
    clearButtonSeqLocked();
    if (seqHolding_ && seqCurRow_ >= 0 && seqCurBit_ >= 0) {
        board_.setPanelButton(seqCurRow_, seqCurBit_, false);
        if (seqMirrorExtra_) {
            for (int b = 1; b < kBoardCount; ++b)
                boards_[size_t(b)]->setPanelButton(seqCurRow_, seqCurBit_, false);
        }
    }
    seqHolding_ = false;
    seqMirrorExtra_ = false;
    seqWaitUs_ = 0;
}

void OpenAmSx240Processor::queueProgramSelectStepsLocked(int prog0to47) {
    const int p = std::clamp(prog0to47, 0, 47);
    clearButtonSeqLocked();
    seqMirrorExtra_ = true;
    for (int b = 1; b < kBoardCount; ++b) {
        if (!boardAwake_[size_t(b)]) boardSyncDirty_[size_t(b)] = true;
    }
    pushButtonStepLocked({ 3, 7 - (p / 8), 32000, 28000 });
    pushButtonStepLocked({ 4, 7 - (p % 8), 32000, 20000 });
}

void OpenAmSx240Processor::clearKeyTrackingLocked() noexcept {
    uiKeys_.fill(false);
    midiKeys_.fill(false);
    activeMappedNote_.fill(-1);
    noteBoardOwner_.fill(-1);
    noteRefCount_.fill(0);
    midiKeyCount_.fill(0);
    boardHeldCount_.fill(0);
}

void OpenAmSx240Processor::releaseMappedKeyLocked(int mappedNote) noexcept {
    const int k = mappedNote - 36;
    if (k < 0 || k >= 61) return;
    if (midiKeyCount_[size_t(k)] > 0) --midiKeyCount_[size_t(k)];
    midiKeys_[size_t(k)] = (midiKeyCount_[size_t(k)] > 0);
}

void OpenAmSx240Processor::performAllNotesOffLocked(bool silenceAudio, bool restoreRelease, bool clearBtnSeq) {
    clearKeyTrackingLocked();
    if (restoreRelease) lastCc64_.fill(127);
    for (int b = 0; b < kBoardCount; ++b) {
        const size_t bi = size_t(b);
        if (b > 0 && !boardAwake_[bi]) {
            if (restoreRelease) boardSyncDirty_[bi] = true;
            continue;
        }
        auto* brd = boards_[bi];
        brd->releaseAllKeys();
        brd->clearMidiHeldNotes(silenceAudio);
        const uint8_t status = uint8_t(0xB0 | (brd->activeMidiChannel() & 0x0F));
        // Prepend no-op CC 120=0 (Tauntek 0x0A70 omits stock ROM's JNB 0x2E.7 guard and re-runs
        // XRAM 0x00F1 with value 0) and send CC 64=127 after so CC 123 cannot re-trigger CC 64=0.
        const uint8_t anoMsg[6] = { status, 120, 0, status, 123, 0 };
        brd->sendMidiMessage(anoMsg, sizeof(anoMsg));
        if (restoreRelease) {
            // SX-240 0x0F97: CC 64 == 0 clamps release <= 20; 1..127 restores full release.
            const uint8_t relMsg[3] = { status, 64, 127 };
            brd->sendMidiMessage(relMsg, 3);
        }
        if (b > 0 && !silenceAudio) {
            boardKeepAwakeSamples_[bi] = std::max(boardKeepAwakeSamples_[bi], int(sampleRate_ * 0.08));
        }
    }
    if (silenceAudio) {
        for (auto* an : analogs_) an->reset();
        for (int b = 1; b < kBoardCount; ++b) {
            boardAwake_[size_t(b)] = false;
            boardKeepAwakeSamples_[size_t(b)] = 0;
            boardTailSamples_[size_t(b)] = 0;
        }
        unisonEnsemble_.reset();
        safetyLimiter_.reset();
        resetAuxDelayLocked();
    }
    if (clearBtnSeq) {
        releaseButtonSeqLocked();
    }
}

void OpenAmSx240Processor::refreshLastRtParamsLocked() {
    const float mv = MidiCcMapping::valueForEntry(ccRtEntries_[0]);
    const float lv = MidiCcMapping::valueForEntry(ccRtEntries_[1]);
    lastRtParams_[0].store(mv, std::memory_order_relaxed);
    lastRtParams_[1].store(lv, std::memory_order_relaxed);
    for (auto* an : analogs_) {
        an->setMasterVolume(mv);
        an->setLowerVolume(lv);
    }
    for (size_t i = 0; i < kNumCcParams; ++i) {
        lastRtParams_[2 + i].store(MidiCcMapping::valueForEntry(ccRtEntries_[2 + i]), std::memory_order_relaxed);
    }
}

void OpenAmSx240Processor::deferMidiBuffer(const juce::MidiBuffer& midiMessages) noexcept {
    for (const auto meta : midiMessages) {
        const uint8_t* raw = meta.data;
        const int sz = meta.numBytes;
        if (raw == nullptr || sz <= 0) continue;
        if (sz <= 3) {
            if (deferredMidiCount_ == kDeferredMidiCap) {
                deferredMidiHead_ = (deferredMidiHead_ + 1) % kDeferredMidiCap;
                --deferredMidiCount_;
            }
            auto& slot = deferredMidi_[deferredMidiTail_];
            slot.size = uint8_t(sz);
            for (int k = 0; k < sz; ++k) slot.data[size_t(k)] = raw[k];
            deferredMidiTail_ = (deferredMidiTail_ + 1) % kDeferredMidiCap;
            ++deferredMidiCount_;
            continue;
        }
        const size_t usz = size_t(sz);
        if (deferredSysexLen_ + usz <= kDeferredSysexCap) {
            std::memcpy(deferredSysex_.data() + deferredSysexLen_, raw, usz);
            deferredSysexLen_ += usz;
        }
    }
}

void OpenAmSx240Processor::drainDeferredMidiLocked(const suite::RtSettings& rt) {
    while (deferredMidiCount_ > 0) {
        const auto m = deferredMidi_[deferredMidiHead_];
        deferredMidiHead_ = (deferredMidiHead_ + 1) % kDeferredMidiCap;
        --deferredMidiCount_;
        if (m.size > 0 && m.size <= 3) {
            handleMidiMessageLocked(juce::MidiMessage(m.data.data(), int(m.size)), rt);
        }
    }
    if (deferredSysexLen_ > 0) {
        board_.sendMidiMessage(deferredSysex_.data(), deferredSysexLen_);
        sendMidiToAwakeExtraBoardsLocked(deferredSysex_.data(), deferredSysexLen_);
        deferredSysexLen_ = 0;
        lastSession_.markDirty();
    }
}

void OpenAmSx240Processor::drainUiCommandsLocked() {
    UiCmd cmd;
    while (uiCmdFifo_.pop(cmd)) {
        switch (cmd.type) {
            case CmdType::PanelButton:
            case CmdType::PanelPress: {
                const bool isPress = (cmd.type == CmdType::PanelPress);
                const auto& panel = board_.panelState();
                const bool inUtilityMode = ((panel.panelLeds[0] & 0x0E) != 0) || ((panel.panelLeds[2] & 0x30) != 0);
                const bool mirror = (cmd.arg1 == 1 && cmd.arg2 >= 0 && cmd.arg2 <= 6)
                                 || (cmd.arg1 == 2 && (cmd.arg2 == 6 || cmd.arg2 == 7))
                                 || (!inUtilityMode && ((cmd.arg1 == 3 && cmd.arg2 >= 2 && cmd.arg2 <= 7)
                                                        || (cmd.arg1 == 4 && cmd.arg2 >= 0 && cmd.arg2 <= 7)));
                if (isPress) board_.pressPanelButtonBriefly(cmd.arg1, cmd.arg2, cmd.arg3);
                if (!isPress) board_.setPanelButton(cmd.arg1, cmd.arg2, cmd.arg3 != 0);
                if (!mirror) break;
                const int keepMs = isPress ? (std::max(cmd.arg3, 40) + 50) : 80;
                for (int b = 1; b < kBoardCount; ++b) {
                    const size_t bi = size_t(b);
                    if (!boardAwake_[bi]) {
                        boardSyncDirty_[bi] = true;
                        continue;
                    }
                    if (isPress) boards_[bi]->pressPanelButtonBriefly(cmd.arg1, cmd.arg2, cmd.arg3);
                    if (!isPress) boards_[bi]->setPanelButton(cmd.arg1, cmd.arg2, cmd.arg3 != 0);
                    boardKeepAwakeSamples_[bi] = std::max(boardKeepAwakeSamples_[bi], int(sampleRate_ * double(keepMs) * 0.001));
                }
                break;
            }
            case CmdType::WheelDelta:
                board_.queueWheelDelta(cmd.arg1);
                break;
            case CmdType::PitchBend:
                for (auto* brd : boards_)
                    brd->setPitchBendLever(cmd.farg);
                break;
            case CmdType::ModWheel:
                applyModWheelLocked(cmd.farg);
                break;
            case CmdType::KeyState:
                if (cmd.arg1 >= 0 && cmd.arg1 < 61) {
                    uiKeys_[size_t(cmd.arg1)] = (cmd.arg2 != 0);
                    board_.setKeyState(cmd.arg1, cmd.arg2 != 0);
                }
                break;
            case CmdType::MemProtect:
                for (auto* brd : boards_)
                    brd->setMemoryProtectRelease(cmd.arg1 != 0);
                break;
            case CmdType::HostClockSync:
                hostClockSync_ = (cmd.arg1 != 0);
                break;
            case CmdType::ParamCell: {
                const int target = cmd.arg1;
                if (target < 0 || target >= 42) break;
                int cur = board_.activeParamMatrixIndex();
                if (cur == target) break;
                releaseButtonSeqLocked();
                seqMirrorExtra_ = false;
                if (cur < 0) {
                    cur = int(board_.masterCpu().iram(0x10));
                    if (cur < 0 || cur >= 42) cur = 0;
                }
                const int curRow = cur / 21;
                int curCol = cur % 21;
                const int dstRow = target / 21;
                const int dstCol = target % 21;
                if (curRow != dstRow) {
                    if (curRow == 0) {
                        if (cur >= 11 && cur < 16) cur += 1;
                        cur += 21;
                    } else {
                        if (cur >= 33 && cur < 37) cur -= 1;
                        cur -= 21;
                    }
                    curCol = cur % 21;
                    pushButtonStepLocked({ 0, 5, 22000, 18000 });
                }
                const int rightSteps = (dstCol - curCol + 21) % 21;
                const int leftSteps = (curCol - dstCol + 21) % 21;
                if (rightSteps == 0 && board_.activeParamMatrixIndex() < 0) {
                    pushButtonStepLocked({ 0, 4, 22000, 18000 });
                    pushButtonStepLocked({ 0, 6, 22000, 18000 });
                } else if (rightSteps <= leftSteps) {
                    for (int i = 0; i < rightSteps; ++i) pushButtonStepLocked({ 0, 4, 22000, 18000 });
                } else {
                    for (int i = 0; i < leftSteps; ++i) pushButtonStepLocked({ 0, 6, 22000, 18000 });
                }
                break;
            }
            case CmdType::ProgramChange: {
                const int p = std::clamp(cmd.arg1, 0, 47);
                currentProgram_.store(p, std::memory_order_relaxed);
                midiCc_.clearPerformance();
                queueProgramSelectStepsLocked(p);
                break;
            }
            case CmdType::QueuedCcMsg:
                enqueuePacedCcLocked(uint8_t(cmd.arg1 & 0x7F), uint8_t(cmd.arg2 & 0x7F), uint8_t(cmd.arg3 & 0x0F));
                break;
            case CmdType::Panic:
                midiCc_.clearPerformance();
                clearCcQueueLocked();
                performAllNotesOffLocked(true, true, false);
                break;
            case CmdType::CopyUpperToLower:
                for (auto* brd : boards_) brd->copyUpperToLower();
                break;
            case CmdType::CopyLowerToUpper:
                for (auto* brd : boards_) brd->copyLowerToUpper();
                break;
            case CmdType::SwapUpperLower:
                for (auto* brd : boards_) brd->swapUpperLower();
                break;
            case CmdType::Reboot:
                // Handled directly off the audio thread in uiReboot() to avoid 2.1s boot stalls in processBlock()
                break;
        }
    }
}

void OpenAmSx240Processor::syncChangedApvtsRtLocked() {
    const float mv = MidiCcMapping::valueForEntry(ccRtEntries_[0]);
    if (std::fabs(mv - lastRtParams_[0].load(std::memory_order_relaxed)) > 1e-5f) {
        lastRtParams_[0].store(mv, std::memory_order_relaxed);
        for (auto* an : analogs_) an->setMasterVolume(mv);
    }
    const float lv = MidiCcMapping::valueForEntry(ccRtEntries_[1]);
    if (std::fabs(lv - lastRtParams_[1].load(std::memory_order_relaxed)) > 1e-5f) {
        lastRtParams_[1].store(lv, std::memory_order_relaxed);
        for (auto* an : analogs_) an->setLowerVolume(lv);
    }
    const uint8_t ch = board_.activeMidiChannel();
    const bool useDirectNvram = (activeFirmware_ == FirmwareVariant::Stock) && board_.isReady();
    uint8_t upper[70]{};
    uint8_t lower[70]{};
    uint8_t modeByte = 0;
    bool nvramDirty = false;
    for (size_t i = 0; i < kNumCcParams; ++i) {
        const float v = MidiCcMapping::valueForEntry(ccRtEntries_[2 + i]);
        if (std::fabs(v - lastRtParams_[2 + i].load(std::memory_order_relaxed)) > 0.25f) {
            lastRtParams_[2 + i].store(v, std::memory_order_relaxed);
            if (useDirectNvram) {
                if (!nvramDirty) {
                    board_.getActivePatchBuffers(upper, lower, modeByte);
                    nvramDirty = true;
                }
                writeCcParamToPatch(kCcParams[i], v, upper);
            } else {
                enqueuePacedCcLocked(kCcParams[i].cc, toTauntekCcValue(kCcParams[i], v), ch);
            }
        }
    }
    if (nvramDirty) {
        upper[69] = sx240::Sx240Board::computePatchChecksum(upper);
        for (auto* brd : boards_)
            brd->setActivePatchBuffers(upper, nullptr, modeByte, false);
    }
}

void OpenAmSx240Processor::pumpDeferredActionsLocked(int stepUs, bool turboMidi) {
    if (ccCooldownUs_ > 0) {
        ccCooldownUs_ = std::max(0, ccCooldownUs_ - stepUs);
    }
    if (ccCooldownUs_ == 0 && ccCount_ > 0) {
        const auto q = ccRing_[ccHead_];
        ccHead_ = (ccHead_ + 1) % kCcCap;
        --ccCount_;
        if (q.cc >= 122) {
            // Guard CC 122/124-127 against Tauntek 0x0A70 re-executing prior CC in XRAM 0x00F1.
            const uint8_t guard[3] = { q.status, 120, 0 };
            board_.sendMidiMessage(guard, 3);
            sendMidiToAwakeExtraBoardsLocked(guard, 3);
        }
        const uint8_t msg[3] = { q.status, q.cc, q.val };
        board_.sendMidiMessage(msg, 3);
        sendMidiToAwakeExtraBoardsLocked(msg, 3);
        ccCooldownUs_ = turboMidi ? 2400 : 4500;
    }

    if (seqWaitUs_ > 0) {
        seqWaitUs_ -= stepUs;
        if (seqWaitUs_ <= 0 && seqHolding_) {
            board_.setPanelButton(seqCurRow_, seqCurBit_, false);
            if (seqMirrorExtra_) {
                for (int b = 1; b < kBoardCount; ++b) {
                    if (boardAwake_[size_t(b)])
                        boards_[size_t(b)]->setPanelButton(seqCurRow_, seqCurBit_, false);
                }
            }
            seqHolding_ = false;
            if (btnSeqCount_ > 0) {
                seqWaitUs_ = btnSeqRing_[btnSeqHead_].gapUs;
                btnSeqHead_ = (btnSeqHead_ + 1) % kBtnCap;
                --btnSeqCount_;
            }
        }
    }
    if (seqWaitUs_ <= 0 && !seqHolding_ && btnSeqCount_ > 0) {
        const auto& s = btnSeqRing_[btnSeqHead_];
        seqCurRow_ = s.row;
        seqCurBit_ = s.bit;
        board_.setPanelButton(seqCurRow_, seqCurBit_, true);
        if (seqMirrorExtra_) {
            for (int b = 1; b < kBoardCount; ++b) {
                const size_t bi = size_t(b);
                if (!boardAwake_[bi]) {
                    boardSyncDirty_[bi] = true;
                    continue;
                }
                boards_[bi]->setPanelButton(seqCurRow_, seqCurBit_, true);
                boardKeepAwakeSamples_[bi] = std::max(boardKeepAwakeSamples_[bi], int(sampleRate_ * 0.08));
            }
        }
        seqHolding_ = true;
        seqWaitUs_ = s.holdUs;
    }
}

void OpenAmSx240Processor::handleMidiMessageLocked(const juce::MidiMessage& msg, const suite::RtSettings& rt) {
    const uint8_t* raw = msg.getRawData();
    const int sz = msg.getRawDataSize();
    if (raw == nullptr || sz <= 0) return;

    // Note-offs of held notes pass the filter, so a filter change cannot leave a note held.
    const bool releasesHeldNote = msg.isNoteOff(true)
        && activeMappedNote_[size_t(int(raw[0] & 0x0F) * 128 + std::clamp(msg.getNoteNumber(), 0, 127))] >= 0;
    if (!releasesHeldNote && !msg.isSysEx() && msg.getChannel() > 0 && rt.midiChannelFilter > 0
        && msg.getChannel() != rt.midiChannelFilter) {
        return;
    }

    if (msg.isController() && sz >= 3) {
        const int cc = msg.getControllerNumber();
        const int val = msg.getControllerValue();
        // Phase 0: Intercept CC 120 (All Sound Off) & CC 123 (All Notes Off) IMMEDIATELY — never pace through ccRing_!
        if (cc == 120 || cc == 123) {
            performAllNotesOffLocked(cc == 120, false, false);
            return;
        }
        // Phase 0: CC 121 Reset All Controllers
        if (cc == 121) {
            clearCcQueueLocked();
            for (auto* brd : boards_) brd->setPitchBendLever(0.0f);
            lastCc64_.fill(127);
            lastMidiPitchBend_.fill(8192);
            applyModWheelLocked(0.0f);
            midiCc_.clearPerformance();
            refreshLastRtParamsLocked();
            const uint8_t relMsg[3] = { uint8_t(0xB0 | (board_.activeMidiChannel() & 0x0F)), 64, 127 };
            board_.sendMidiMessage(relMsg, 3);
            sendMidiToAwakeExtraBoardsLocked(relMsg, 3);
            return;
        }
        // Evaluate user MIDI CC mapping before built-in CC routing
        if (midiCc_.applyCc(cc, val)) {
            syncChangedApvtsRtLocked();
            lastSession_.markDirty();
            return;
        }
        if (cc == 1) {
            applyModWheelLocked(float(val) / 127.0f);
            return;
        }
        if (cc == 64) {
            const int clampedVal = std::clamp(val, 0, 127);
            const uint8_t susVal = rt.sustainInverted ? uint8_t(127 - clampedVal) : uint8_t(clampedVal);
            lastCc64_[size_t(raw[0] & 0x0F)] = susVal;
            const uint8_t susMsg[3] = { raw[0], 64, susVal };
            board_.sendMidiMessage(susMsg, 3);
            sendMidiToAwakeExtraBoardsLocked(susMsg, 3);
            lastSession_.markDirty();
            return;
        }
        enqueuePacedCcLocked(raw[1], raw[2], uint8_t(raw[0] & 0x0F));
        lastSession_.markDirty();
        return;
    }

    if (msg.isProgramChange() && sz >= 2) {
        if (rt.ignoreProgramChange) return;
        midiCc_.clearPerformance();
        currentProgram_.store(std::clamp(int(raw[1]), 0, 47), std::memory_order_relaxed);
        board_.sendMidiMessage(raw, size_t(sz));
        sendMidiToAwakeExtraBoardsLocked(raw, size_t(sz));
        lastSession_.markDirty();
        return;
    }

    if (msg.isNoteOn()) {
        const int ch = int(raw[0] & 0x0F);
        const int rawNote = std::clamp(msg.getNoteNumber(), 0, 127);
        const size_t idx = size_t(ch * 128 + rawNote);
        const int prevMapped = activeMappedNote_[idx];
        if (prevMapped >= 0) {
            releaseMappedKeyLocked(prevMapped);
            sendNoteOffToOwnerLocked(ch, prevMapped, uint8_t(0x80 | ch), 0);
            activeMappedNote_[idx] = -1;
        }
        const int note = suite::applyScaleLock(rawNote, rt.scaleLockRoot,
                                               static_cast<suite::ScaleLockType>(rt.scaleLockType));
        const uint8_t vel = uint8_t(suite::shapeVelocity127(msg.getVelocity(), rt.velocityCurve));
        if (vel == 0) {
            sendNoteOffToOwnerLocked(ch, note, uint8_t(0x80 | ch), 0);
            return;
        }
        activeMappedNote_[idx] = int8_t(note);
        const int k = note - 36;
        if (k >= 0 && k < 61) {
            if (midiKeyCount_[size_t(k)] < 255) ++midiKeyCount_[size_t(k)];
            midiKeys_[size_t(k)] = true;
        }
        const size_t mappedIdx = size_t(ch * 128 + note);
        int chosen = noteBoardOwner_[mappedIdx];
        const bool alreadyOwned = (chosen >= 0 && chosen < kBoardCount);
        if (alreadyOwned && noteRefCount_[mappedIdx] < 255) {
            ++noteRefCount_[mappedIdx];
        }
        if (!alreadyOwned) {
            chosen = chooseBoardForNoteLocked(ch, note);
            if (chosen > 0) wakeExtraBoardLocked(chosen);
            noteBoardOwner_[mappedIdx] = int8_t(chosen);
            noteRefCount_[mappedIdx] = 1;
            ++boardHeldCount_[size_t(chosen)];
        }
        const uint8_t nb[3] = { raw[0], uint8_t(note & 0x7F), vel };
        boards_[size_t(chosen)]->sendMidiMessage(nb, 3);
        if (chosen > 0) {
            boardKeepAwakeSamples_[size_t(chosen)] = std::max(boardKeepAwakeSamples_[size_t(chosen)], int(sampleRate_ * 0.12));
            boardTailSamples_[size_t(chosen)] = std::max(boardTailSamples_[size_t(chosen)], int(sampleRate_ * 0.05));
        }
        return;
    }

    if (msg.isNoteOff(true)) {
        const int ch = int(raw[0] & 0x0F);
        const int rawNote = std::clamp(msg.getNoteNumber(), 0, 127);
        const size_t idx = size_t(ch * 128 + rawNote);
        const int stored = activeMappedNote_[idx];
        const int note = (stored >= 0)
            ? stored
            : suite::applyScaleLock(rawNote, rt.scaleLockRoot,
                                    static_cast<suite::ScaleLockType>(rt.scaleLockType));
        activeMappedNote_[idx] = -1;
        if (stored >= 0) releaseMappedKeyLocked(stored);
        sendNoteOffToOwnerLocked(ch, note, raw[0], sz >= 3 ? raw[2] : uint8_t(0));
        return;
    }

    if (msg.isPitchWheel()) {
        lastMidiPitchBend_[size_t(raw[0] & 0x0F)] = uint16_t(std::clamp(msg.getPitchWheelValue(), 0, 16383));
    }
    board_.sendMidiMessage(raw, size_t(sz));
    sendMidiToAwakeExtraBoardsLocked(raw, size_t(sz));
    if (msg.isSysEx()) lastSession_.markDirty();
}

void OpenAmSx240Processor::syncExtraBoardsFromPrimaryLocked(bool reloadRoms) {
    noteBoardOwner_.fill(-1);
    noteRefCount_.fill(0);
    boardHeldCount_.fill(0);
    boardKeepAwakeSamples_.fill(0);
    boardTailSamples_.fill(0);
    boardBlockPeak_.fill(0.0f);
    channelRrCursor_.fill(0);
    lastCc64_.fill(127);
    lastMidiPitchBend_.fill(8192);
    boardAwake_ = { true, false, false };
    boardSyncDirty_.fill(false);

    for (int b = 1; b < kBoardCount; ++b) {
        auto* an = analogs_[size_t(b)];
        an->setMasterVolume(analog_.masterVolume());
        an->setLowerVolume(analog_.lowerVolume());
        an->setVintageDrift(extSettings_.rt.vintageDrift);
        an->setSampleRate(sampleRate_);
    }

    if (board_.isReady()) {
        const auto& mRom = (activeFirmware_ == FirmwareVariant::Stock && !stockMasterRom_.empty())
                         ? stockMasterRom_ : tauntekMasterRom_;
        *scratchSnap_ = board_.saveSnapshot();
        if ((board_.panelState().panelLeds[2] & 0x10) != 0)
            scratchSnap_->master.iram[0x2C] &= uint8_t(~0x01u);
        for (int b = 1; b < kBoardCount; ++b) {
            auto* brd = boards_[size_t(b)];
            const bool loadRomsNow = (reloadRoms || !brd->isReady()) && !mRom.empty() && !slaveRom_.empty();
            if (loadRomsNow) {
                brd->loadRomsWithSnapshot(mRom.data(), mRom.size(),
                                          slaveRom_.data(), slaveRom_.size(), *scratchSnap_);
            }
            if (!loadRomsNow) {
                brd->loadSnapshot(*scratchSnap_);
            }
            brd->setMemoryProtectRelease(board_.isMemoryProtectReleased());
            brd->setPitchBendLever(board_.pitchBendLever());
            brd->setPanelButton(2, 7, modWheelEngagedLfo_);
        }
    }
    if (!board_.isReady()) {
        const auto& nv = board_.nvram();
        for (int b = 1; b < kBoardCount; ++b) {
            boards_[size_t(b)]->setNvram(nv.data(), nv.size());
            boards_[size_t(b)]->setMemoryProtectRelease(board_.isMemoryProtectReleased());
        }
    }

    board_.getActivePatchBuffers(mirroredSound_.upper.data(), mirroredSound_.lower.data(), mirroredSound_.modeByte);
    mirroredSound_.masterTune = board_.nvram()[0x00E3];
    mirroredSound_.panelLeds1 = uint8_t(board_.panelState().panelLeds[1] & 0x7Fu);
    mirroredSound_.panelLeds2 = uint8_t(board_.panelState().panelLeds[2] & 0x40u);
    mirroredSound_.midiChannel = board_.activeMidiChannel();
    mirroredSound_.omniOff = board_.isOmniOff();
    mirroredSound_.valid = true;
}

void OpenAmSx240Processor::sendMidiToAwakeExtraBoardsLocked(const uint8_t* data, size_t len, bool markAsleepDirty) {
    if (data == nullptr || len == 0) return;
    for (int b = 1; b < kBoardCount; ++b) {
        const size_t bi = size_t(b);
        if (!boardAwake_[bi]) {
            if (markAsleepDirty) boardSyncDirty_[bi] = true;
            continue;
        }
        boards_[bi]->sendMidiMessage(data, len);
        boardKeepAwakeSamples_[bi] = std::max(boardKeepAwakeSamples_[bi], int(sampleRate_ * 0.05));
    }
}

int OpenAmSx240Processor::chooseBoardForNoteLocked(int ch, int /*note*/) {
    const auto& nv = board_.nvram();
    const uint8_t modeByte = nv[0x0046];
    const uint8_t panel1 = board_.panelState().panelLeds[1];
    const bool isSplit = ((panel1 & 0x40) != 0) || ((modeByte & 0x40) != 0);
    const bool isDual = !isSplit && (((panel1 & 0x20) != 0) || ((modeByte & 0x20) != 0));
    const bool upperMono = (nv[0x003B] & 0x08) != 0;
    const bool upperPoly4 = (nv[0x003B] & 0x04) != 0;
    const bool lowerMono = (nv[0x00BB] & 0x08) != 0;
    const bool lowerPoly4 = (nv[0x00BB] & 0x04) != 0;

    int boardCap = kVoicesPerBoard;
    int voicesPerNote = 1;
    if (isSplit) {
        // Split mode: bits 0..2 select 2-6 (0x01), 4-4 (0x02), or 6-2 (0x04).
        int lowerVoices = 2;
        if ((modeByte & 0x02) != 0) lowerVoices = 4;
        if ((modeByte & 0x04) != 0) lowerVoices = 6;
        const int upperVoices = kVoicesPerBoard - lowerVoices;
        const int halfLower = std::max(1, lowerVoices / 2);
        const int halfUpper = std::max(1, upperVoices / 2);
        const int effLower = lowerPoly4 ? halfLower : lowerVoices;
        const int effUpper = upperPoly4 ? halfUpper : upperVoices;
        const int lowerCh = int((board_.activeMidiChannel() + 1) & 0x0F);
        if (ch == lowerCh) {
            if (lowerMono) return 0;
            boardCap = effLower;
            voicesPerNote = lowerPoly4 ? 2 : 1;
        }
        if (ch != lowerCh) {
            if (upperMono) return 0;
            boardCap = std::min(effUpper, effLower);
            voicesPerNote = (upperPoly4 || lowerPoly4) ? 2 : 1;
        }
    }
    if (isDual) {
        if (upperMono || lowerMono) return 0;
        boardCap = 4;
        voicesPerNote = 2;
    }
    if (!isSplit && !isDual) {
        if (upperMono) return 0;
        if (upperPoly4) {
            boardCap = 4;
            voicesPerNote = 2;
        }
    }

    int uiHeld = 0;
    for (bool down : uiKeys_) {
        if (down) ++uiHeld;
    }
    std::array<int, kBoardCount> loads{};
    for (int b = 0; b < kBoardCount; ++b) {
        const size_t bi = size_t(b);
        int sounding = 0;
        if (b == 0 || boardAwake_[bi]) {
            const uint8_t mask = uint8_t(analogs_[bi]->activeVoiceMask() | boards_[bi]->gateLatch());
            sounding = int(std::bitset<8>(mask).count());
        }
        const int soundingNotes = (sounding + voicesPerNote - 1) / voicesPerNote;
        const int held = boardHeldCount_[bi] + (b == 0 ? uiHeld : 0);
        loads[bi] = std::max(held, soundingNotes);
    }

    const size_t chIdx = size_t(ch & 0x0F);
    const int cursor = channelRrCursor_[chIdx];

    // Prefer the least-busy awake board with a free voice slot so <=8-voice play keeps extra boards asleep.
    int chosen = -1;
    int bestLoad = boardCap;
    for (int step = 0; step < kBoardCount; ++step) {
        const int b = (cursor + step) % kBoardCount;
        const size_t bi = size_t(b);
        if ((b == 0 || boardAwake_[bi]) && loads[bi] < bestLoad) {
            bestLoad = loads[bi];
            chosen = b;
        }
    }
    if (chosen >= 0) {
        channelRrCursor_[chIdx] = (chosen + 1) % kBoardCount;
        return chosen;
    }

    // Wake a sleeping board when all awake boards are full.
    for (int b = 1; b < kBoardCount; ++b) {
        if (!boardAwake_[size_t(b)]) {
            channelRrCursor_[chIdx] = (b + 1) % kBoardCount;
            return b;
        }
    }

    // All 3 boards are full (>= 24 voices): steal from the least-held board round-robin per channel.
    int bestHeld = 100000;
    chosen = cursor;
    for (int step = 0; step < kBoardCount; ++step) {
        const int b = (cursor + step) % kBoardCount;
        const size_t bi = size_t(b);
        const int held = boardHeldCount_[bi] + (b == 0 ? uiHeld : 0);
        if (held < bestHeld) {
            bestHeld = held;
            chosen = b;
        }
    }
    channelRrCursor_[chIdx] = (chosen + 1) % kBoardCount;
    return chosen;
}

void OpenAmSx240Processor::wakeExtraBoardLocked(int boardIdx) {
    if (boardIdx <= 0 || boardIdx >= kBoardCount) return;
    const size_t bi = size_t(boardIdx);
    if (boardAwake_[bi]) return;
    boardAwake_[bi] = true;
    if (boardSyncDirty_[bi] && board_.isReady()) {
        auto* brd = boards_[bi];
        *scratchSnap_ = board_.saveSnapshot();
        // Never copy a running sequencer from Board 0 onto an auxiliary voice board.
        if ((board_.panelState().panelLeds[2] & 0x10) != 0)
            scratchSnap_->master.iram[0x2C] &= uint8_t(~0x01u);
        const bool needRoms = !brd->isReady();
        if (needRoms) {
            const auto& mRom = (activeFirmware_ == FirmwareVariant::Stock && !stockMasterRom_.empty())
                             ? stockMasterRom_ : tauntekMasterRom_;
            if (!mRom.empty() && !slaveRom_.empty()) {
                brd->loadRomsWithSnapshot(mRom.data(), mRom.size(),
                                          slaveRom_.data(), slaveRom_.size(), *scratchSnap_);
            }
        }
        if (!needRoms) {
            brd->loadSnapshot(*scratchSnap_);
        }
        if (brd->gateLatch() != 0) {
            const uint8_t lowerStatus = uint8_t(0xB0 | ((brd->activeMidiChannel() + 1) & 0x0F));
            const uint8_t lowerAno[6] = { lowerStatus, 120, 0, lowerStatus, 123, 0 };
            brd->sendMidiMessage(lowerAno, sizeof(lowerAno));
            for (int step = 0; step < 8 && brd->gateLatch() != 0; ++step)
                brd->stepMicroseconds(5000);
        }
        brd->setMemoryProtectRelease(board_.isMemoryProtectReleased());
        brd->setPitchBendLever(board_.pitchBendLever());
        brd->setPanelButton(2, 7, modWheelEngagedLfo_);
        for (uint8_t c = 0; c < 16; ++c) {
            if (lastCc64_[c] != 127) {
                const uint8_t cc64Msg[3] = { uint8_t(0xB0 | c), 64, lastCc64_[c] };
                brd->sendMidiMessage(cc64Msg, 3);
            }
            if (lastMidiPitchBend_[c] != 8192) {
                const uint16_t pb = lastMidiPitchBend_[c];
                const uint8_t pbMsg[3] = { uint8_t(0xE0 | c), uint8_t(pb & 0x7F), uint8_t((pb >> 7) & 0x7F) };
                brd->sendMidiMessage(pbMsg, 3);
            }
        }
        analogs_[bi]->reset();
        boardSyncDirty_[bi] = false;
    }
    boardKeepAwakeSamples_[bi] = std::max(boardKeepAwakeSamples_[bi], int(sampleRate_ * 0.12));
    boardTailSamples_[bi] = std::max(boardTailSamples_[bi], int(sampleRate_ * 0.05));
}

void OpenAmSx240Processor::sendNoteOffToOwnerLocked(int ch, int note, uint8_t statusByte, uint8_t relVel) {
    const size_t mappedIdx = size_t((ch & 0x0F) * 128 + std::clamp(note, 0, 127));
    const int owner = noteBoardOwner_[mappedIdx];
    const uint8_t nb[3] = { statusByte, uint8_t(note & 0x7F), relVel };
    if (owner >= 0 && owner < kBoardCount) {
        if (noteRefCount_[mappedIdx] > 1) {
            --noteRefCount_[mappedIdx];
            return;
        }
        noteRefCount_[mappedIdx] = 0;
        noteBoardOwner_[mappedIdx] = -1;
        const size_t ob = size_t(owner);
        if (boardHeldCount_[ob] > 0) --boardHeldCount_[ob];
        boards_[ob]->sendMidiMessage(nb, 3);
        if (owner > 0) {
            boardKeepAwakeSamples_[ob] = std::max(boardKeepAwakeSamples_[ob], int(sampleRate_ * 0.06));
        }
        return;
    }
    board_.sendMidiMessage(nb, 3);
    sendMidiToAwakeExtraBoardsLocked(nb, 3, false);
}

void OpenAmSx240Processor::syncLiveBoard0EditsLocked() {
    if (!board_.isReady()) return;
    std::array<uint8_t, 70> curUpper{};
    std::array<uint8_t, 70> curLower{};
    uint8_t curMode = 0;
    board_.getActivePatchBuffers(curUpper.data(), curLower.data(), curMode);
    const uint8_t curTune = board_.nvram()[0x00E3];
    const uint8_t curPanel1 = uint8_t(board_.panelState().panelLeds[1] & 0x7Fu);
    const uint8_t curPanel2 = uint8_t(board_.panelState().panelLeds[2] & 0x40u);
    const uint8_t curCh = board_.activeMidiChannel();
    const bool curOmni = board_.isOmniOff();

    if (mirroredSound_.valid
        && curUpper == mirroredSound_.upper
        && curLower == mirroredSound_.lower
        && curMode == mirroredSound_.modeByte
        && curTune == mirroredSound_.masterTune
        && curPanel1 == mirroredSound_.panelLeds1
        && curPanel2 == mirroredSound_.panelLeds2
        && curCh == mirroredSound_.midiChannel
        && curOmni == mirroredSound_.omniOff) {
        return;
    }

    mirroredSound_.upper = curUpper;
    mirroredSound_.lower = curLower;
    mirroredSound_.modeByte = curMode;
    mirroredSound_.masterTune = curTune;
    mirroredSound_.panelLeds1 = curPanel1;
    mirroredSound_.panelLeds2 = curPanel2;
    mirroredSound_.midiChannel = curCh;
    mirroredSound_.omniOff = curOmni;
    mirroredSound_.valid = true;

    for (int b = 1; b < kBoardCount; ++b) {
        const size_t bi = size_t(b);
        if (!boardAwake_[bi]) {
            boardSyncDirty_[bi] = true;
            continue;
        }
        if (boards_[bi]->hasPendingUart()) continue;
        std::array<uint8_t, 70> bUpper{};
        std::array<uint8_t, 70> bLower{};
        uint8_t bMode = 0;
        boards_[bi]->getActivePatchBuffers(bUpper.data(), bLower.data(), bMode);
        if (bUpper != curUpper || bLower != curLower || bMode != curMode) {
            boards_[bi]->setActivePatchBuffers(curUpper.data(), curLower.data(), curMode, true);
        }
    }
}

void OpenAmSx240Processor::updateExtraBoardSleepLocked(int numSamples) {
    for (int b = 1; b < kBoardCount; ++b) {
        const size_t bi = size_t(b);
        if (!boardAwake_[bi]) continue;
        boardKeepAwakeSamples_[bi] = std::max(0, boardKeepAwakeSamples_[bi] - numSamples);
        const bool hwActive = board_.isReady()
                           && ((analogs_[bi]->activeVoiceMask() != 0) || (boards_[bi]->gateLatch() != 0));
        // Threshold stays above ST-17 BBD idle hiss (~-66 dBFS) so Ensemble-on boards sleep cleanly once silent.
        const bool busy = (boardHeldCount_[bi] > 0)
                       || (boardKeepAwakeSamples_[bi] > 0)
                       || (board_.isReady() && boards_[bi]->hasPendingUart())
                       || hwActive
                       || (boardBlockPeak_[bi] > 2.0e-3f);
        if (busy) {
            boardTailSamples_[bi] = int(sampleRate_ * 0.05);
            continue;
        }
        boardTailSamples_[bi] = std::max(0, boardTailSamples_[bi] - numSamples);
        if (boardTailSamples_[bi] <= 0) {
            boardAwake_[bi] = false;
        }
    }
}

void OpenAmSx240Processor::emitOutgoingMidi(juce::MidiBuffer& midiMessages) {
    uint8_t byte = 0;
    while (midiOutByteFifo_.pop(byte)) {
        midiOutFramer_.pushByteToMidiBuffer(byte, 0, midiMessages);
    }
}

void OpenAmSx240Processor::prepareToPlay(double sampleRate, int /*samplesPerBlock*/) {
    int latency = 0;
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        sampleRate_ = std::max(8000.0, sampleRate);
        for (auto* an : analogs_) an->setSampleRate(sampleRate_);
        usAccum_ = 0.0;
        lastPpq_ = -1.0;
        midiOutFramer_.reset();
        unisonEnsemble_.prepare(sampleRate_);
        safetyLimiter_.prepare(sampleRate_);
        resetAuxDelayLocked();
        const auto limMode = suite::SafetyLimiter::effectiveMode(extSettings_.rt.limiterMode, extSettings_.rt.zeroLatencyMode);
        safetyLimiter_.setMode(limMode);
        latency = suite::SafetyLimiter::latencyForMode(limMode);
    }
    setLatencySamples(latency);
}

void OpenAmSx240Processor::updateLatencyOnMessageThread() {
    const auto limMode = extSettings_.rt.zeroLatencyMode && extSettings_.rt.limiterMode == int(suite::SafetyLimiter::Mode::Lookahead)
                       ? suite::SafetyLimiter::Mode::Brickwall
                       : static_cast<suite::SafetyLimiter::Mode>(std::clamp(extSettings_.rt.limiterMode, 0, 3));
    safetyLimiter_.setMasterVolumeDb(extSettings_.rt.masterVolumeDb);
    safetyLimiter_.setMode(limMode);
    safetyLimiter_.setCeilingDb(extSettings_.rt.limiterCeilingDb);
    const int lat = safetyLimiter_.latencySamples();
    if (getLatencySamples() != lat)
        setLatencySamples(lat);
}

void OpenAmSx240Processor::resetAuxDelayLocked() noexcept {
    upperDelayRing_.fill(0.0f);
    lowerDelayRing_.fill(0.0f);
    auxDelayPos_ = 0;
    auxDelayWasLookahead_ = false;
}

void OpenAmSx240Processor::releaseResources() {
    std::lock_guard<std::mutex> lock(boardMutex_);
    unisonEnsemble_.reset();
}

void OpenAmSx240Processor::reset() {
    std::lock_guard<std::mutex> lock(boardMutex_);
    midiCc_.clearPerformance();
    clearCcQueueLocked();
    midiOutFramer_.reset();
    performAllNotesOffLocked(true, true, true);
}

bool OpenAmSx240Processor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono()) {
        return false;
    }
    for (int i = 1; i < layouts.outputBuses.size(); ++i) {
        const auto& set = layouts.outputBuses.getReference(i);
        if (!set.isDisabled() && set != juce::AudioChannelSet::stereo()) {
            return false;
        }
    }
    return true;
}

void OpenAmSx240Processor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    buffer.clear();
    if (bypassReleased_) return;
    // Hosts drop MIDI while bypassed, so a note-off sent then is lost. Release every note once.
    std::unique_lock<std::mutex> lock(boardMutex_, std::try_to_lock);
    if (!lock.owns_lock()) return;
    performAllNotesOffLocked(false, false, false);
    // A deferred note-on would play on resume without its note-off.
    deferredMidiHead_ = deferredMidiTail_ = deferredMidiCount_ = 0;
    bypassReleased_ = true;
}

void OpenAmSx240Processor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) {
    bypassReleased_ = false;
    juce::ScopedNoDenormals noDenormals;
    const auto t0 = std::chrono::steady_clock::now();
    buffer.clear();

    const int numSamples = buffer.getNumSamples();
    const int totalBufCh = buffer.getNumChannels();
    if (numSamples <= 0 || totalBufCh <= 0) {
        // A VST3 host can send MIDI in a zero-sample call.
        deferMidiBuffer(midiMessages);
        midiMessages.clear();
        return;
    }

    // Phase 0: Bounds-checked directly against buffer.getNumChannels() so 1-channel buffers never read OOB!
    const int bus0Ch = getChannelCountOfBus(false, 0);
    const int mainCh = std::min(totalBufCh, std::max(1, bus0Ch));
    float* outL = buffer.getWritePointer(0);
    float* outR = (mainCh > 1) ? buffer.getWritePointer(1) : outL;
    const bool isStereoMain = (mainCh > 1);

    float* upperL = nullptr;
    float* upperR = nullptr;
    int chOff = bus0Ch;
    const int bus1Ch = (getBusCount(false) > 1) ? getChannelCountOfBus(false, 1) : 0;
    if (getBusCount(false) > 1 && getBus(false, 1)->isEnabled() && bus1Ch >= 2 && chOff + 2 <= totalBufCh) {
        upperL = buffer.getWritePointer(chOff);
        upperR = buffer.getWritePointer(chOff + 1);
    }
    chOff += bus1Ch;

    float* lowerL = nullptr;
    float* lowerR = nullptr;
    const int bus2Ch = (getBusCount(false) > 2) ? getChannelCountOfBus(false, 2) : 0;
    if (getBusCount(false) > 2 && getBus(false, 2)->isEnabled() && bus2Ch >= 2 && chOff + 2 <= totalBufCh) {
        lowerL = buffer.getWritePointer(chOff);
        lowerR = buffer.getWritePointer(chOff + 1);
    }

    const auto rt = rtSettingsBuf_.read();
    const auto limMode = rt.zeroLatencyMode && rt.limiterMode == int(suite::SafetyLimiter::Mode::Lookahead)
                       ? suite::SafetyLimiter::Mode::Brickwall
                       : static_cast<suite::SafetyLimiter::Mode>(std::clamp(rt.limiterMode, 0, 3));
    safetyLimiter_.setMasterVolumeDb(rt.masterVolumeDb);
    safetyLimiter_.setMode(limMode);
    safetyLimiter_.setCeilingDb(rt.limiterCeilingDb);

    std::unique_lock<std::mutex> lock(boardMutex_, std::try_to_lock);
    int retry = 0;
    while (!lock.owns_lock() && retry < 8) {
        int spin = 0;
        while (spin < 64) {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
            _mm_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
            __asm__ __volatile__("yield" ::: "memory");
#endif
            ++spin;
        }
        if (lock.try_lock())
            break;
        ++retry;
    }
    if (!lock.owns_lock()) {
        deferMidiBuffer(midiMessages);
        midiMessages.clear();
        return;
    }

    for (auto* an : analogs_) an->setVintageDrift(rt.vintageDrift);
    drainDeferredMidiLocked(rt);
    drainUiCommandsLocked();
    syncChangedApvtsRtLocked();

    if (!board_.isReady()) {
        for (const auto meta : midiMessages) {
            handleMidiMessageLocked(meta.getMessage(), rt);
        }
        boardBlockPeak_.fill(0.0f);
        updateExtraBoardSleepLocked(numSamples);
        midiMessages.clear();
        emitOutgoingMidi(midiMessages);
        publishUiSnapshotLocked();
        return;
    }

    bool hasHostClock = false;
    double blockPpqStart = 0.0;
    double ppqPerSample = 0.0;
    if (hostClockSync_) {
        if (auto* ph = getPlayHead()) {
            if (const auto pos = ph->getPosition()) {
                if (pos->getIsPlaying()) {
                    if (const auto ppq = pos->getPpqPosition()) {
                        const auto bpmOpt = pos->getBpm();
                        const double rawBpm = bpmOpt ? *bpmOpt : 120.0;
                        const double bpm = std::isfinite(rawBpm) ? std::max(1.0, rawBpm) : 120.0;
                        blockPpqStart = *ppq;
                        ppqPerSample = (bpm / 60.0) / sampleRate_;
                        hasHostClock = true;
                    }
                }
            }
        }
    }
    if (!hasHostClock) {
        lastPpq_ = -1.0;
    }

    auto midiIt = midiMessages.begin();
    const double clockScale = std::clamp(double(rt.dspClockPercent) / 100.0, 0.5, 1.5);
    for (auto* an : analogs_) an->setDcoClockScale(clockScale);
    const double usPerSample = (1000000.0 / sampleRate_) * clockScale;
    const bool useLookahead = (limMode == suite::SafetyLimiter::Mode::Lookahead);
    if (useLookahead && !auxDelayWasLookahead_) {
        upperDelayRing_.fill(0.0f);
        lowerDelayRing_.fill(0.0f);
        auxDelayPos_ = 0;
    }
    auxDelayWasLookahead_ = useLookahead;
    boardBlockPeak_.fill(0.0f);

    for (int i = 0; i < numSamples; ++i) {
        while (midiIt != midiMessages.end() && (*midiIt).samplePosition <= i) {
            handleMidiMessageLocked((*midiIt).getMessage(), rt);
            ++midiIt;
        }

        if (hasHostClock) {
            const double curPpq = blockPpqStart + double(i) * ppqPerSample;
            if (shouldPulseExtClock(curPpq, lastPpq_, ppqPerSample)) {
                board_.pulseExtClock();
            }
            lastPpq_ = curPpq;
        }

        usAccum_ += usPerSample;
        const int stepUs = int(usAccum_);
        if (stepUs > 0) {
            pumpDeferredActionsLocked(stepUs, rt.turboMidi);
            board_.stepMicroseconds(stepUs);
            for (int b = 1; b < kBoardCount; ++b) {
                if (boardAwake_[size_t(b)])
                    boards_[size_t(b)]->stepMicroseconds(stepUs);
            }
            usAccum_ -= double(stepUs);
        }

        const sx240::VoiceBoardState hw = board_.getVoiceBoardState();

        float l = 0.0f, r = 0.0f, uS = 0.0f, lS = 0.0f;
        analog_.processSampleMulti(hw, l, r, upperL ? &uS : nullptr, lowerL ? &lS : nullptr);
        for (int b = 1; b < kBoardCount; ++b) {
            const size_t bi = size_t(b);
            if (!boardAwake_[bi]) continue;
            const sx240::VoiceBoardState hwb = boards_[bi]->getVoiceBoardState();
            float bl = 0.0f, br = 0.0f, bu = 0.0f, blw = 0.0f;
            analogs_[bi]->processSampleMulti(hwb, bl, br, upperL ? &bu : nullptr, lowerL ? &blw : nullptr);
            boardBlockPeak_[bi] = std::max(boardBlockPeak_[bi], std::max(std::fabs(bl), std::fabs(br)));
            l += bl;
            r += br;
            uS += bu;
            lS += blw;
        }
        if (isStereoMain) {
            outL[i] = l;
            outR[i] = r;
        } else {
            outL[i] = 0.5f * (l + r);
        }
        if (useLookahead) {
            const size_t wIdx = static_cast<size_t>(auxDelayPos_);
            const size_t rIdx = static_cast<size_t>((auxDelayPos_ - suite::SafetyLimiter::kLookaheadSamples) & suite::SafetyLimiter::kRingMask);
            upperDelayRing_[wIdx] = upperL ? uS : 0.0f;
            lowerDelayRing_[wIdx] = lowerL ? lS : 0.0f;
            uS = upperDelayRing_[rIdx];
            lS = lowerDelayRing_[rIdx];
            auxDelayPos_ = (auxDelayPos_ + 1) & suite::SafetyLimiter::kRingMask;
        }
        if (upperL && upperR) { upperL[i] = uS; upperR[i] = uS; }
        if (lowerL && lowerR) { lowerL[i] = lS; lowerR[i] = lS; }

        if ((++scopeDecim_ & 7) == 0) {
            scopeL_[size_t(scopePos_)] = l;
            scopeR_[size_t(scopePos_)] = r;
            scopePos_ = (scopePos_ + 1) & 127;
        }
    }

    while (midiIt != midiMessages.end()) {
        handleMidiMessageLocked((*midiIt).getMessage(), rt);
        ++midiIt;
    }
    syncLiveBoard0EditsLocked();
    updateExtraBoardSleepLocked(numSamples);

    suite::AnalogUnisonEnsemble::Params unisonParams;
    unisonParams.enabled = MidiCcMapping::valueForEntry(unisonCcEntries_[0]) >= 0.5f;
    unisonParams.model = std::clamp(static_cast<int>(std::lround(MidiCcMapping::valueForEntry(unisonCcEntries_[1]))), 0, 2);
    unisonParams.voices = std::clamp(static_cast<int>(std::lround(MidiCcMapping::valueForEntry(unisonCcEntries_[2]))), 2, 12);
    unisonParams.detuneCents = std::clamp(MidiCcMapping::valueForEntry(unisonCcEntries_[3]), 0.0f, 50.0f);
    unisonParams.spread = std::clamp(MidiCcMapping::valueForEntry(unisonCcEntries_[4]) * 0.01f, 0.0f, 1.0f);
    unisonParams.body = std::clamp(MidiCcMapping::valueForEntry(unisonCcEntries_[5]) * 0.01f, 0.0f, 1.0f);
    unisonParams.vintage = std::clamp(MidiCcMapping::valueForEntry(unisonCcEntries_[6]) * 0.01f, 0.0f, 1.0f);
    if (isStereoMain) {
        unisonEnsemble_.process(outL, outR, numSamples, unisonParams);
    } else {
        float monoR[64];
        for (int pos = 0; pos < numSamples; pos += 64) {
            const int chunk = std::min(64, numSamples - pos);
            std::copy_n(outL + pos, chunk, monoR);
            unisonEnsemble_.process(outL + pos, monoR, chunk, unisonParams);
            for (int k = 0; k < chunk; ++k)
                outL[pos + k] = 0.5f * (outL[pos + k] + monoR[k]);
        }
    }

    // Run SafetyLimiter (master volume dB + limiter), metronome, and WAV tap on BOTH stereo and mono tracks!
    safetyLimiter_.process(outL, isStereoMain ? outR : outL, numSamples);
    auto& bridge = suite::StandaloneAudioBridge::instance();
    bridge.mixMetronomeIfEnabled(outL, isStereoMain ? outR : outL, numSamples, sampleRate_);
    const float* tapPtrs[2] = { outL, isStereoMain ? outR : outL };
    bridge.tapAudioBlock(tapPtrs, 2, numSamples);

    float pkL = 0.0f, pkR = 0.0f;
    for (int i = 0; i < numSamples; ++i) {
        pkL = std::max(pkL, std::fabs(outL[i]));
        pkR = std::max(pkR, std::fabs(outR[i]));
    }
    lastPeakL_ = std::max(lastPeakL_ * 0.85f, pkL);
    lastPeakR_ = std::max(lastPeakR_ * 0.85f, pkR);

    const auto elapsedUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    const double budgetUs = (double(numSamples) / std::max(8000.0, sampleRate_)) * 1e6;
    lastCpuPct_ = float(std::clamp((elapsedUs / std::max(1.0, budgetUs)) * 100.0, 0.0, 100.0));

    midiMessages.clear();
    emitOutgoingMidi(midiMessages);
    publishUiSnapshotLocked();
}

void OpenAmSx240Processor::setCurrentProgram(int index) {
    uiSelectProgram(std::clamp(index, 0, 47));
}

const juce::String OpenAmSx240Processor::getProgramName(int index) {
    const int p = std::clamp(index, 0, 47);
    const char bank = char('A' + (p / 8));
    const int num = (p % 8) + 1;
    std::array<char, 9> name{};
    {
        std::lock_guard<std::mutex> lock(patchNamesReadMutex_);
        name = patchNamesBuf_.read().names[size_t(p)];
    }
    name[8] = '\0';
    // Not formatted("%s"): Windows _vsnwprintf reads a char* %s argument as UTF-16.
    return juce::String::formatted("%c-%d ", bank, num) + juce::String(name.data());
}

void OpenAmSx240Processor::getStateInformation(juce::MemoryBlock& destData) {
    juce::ValueTree root("OpenSX240State");
    root.setProperty("version", 3, nullptr);
    root.setProperty("program", currentProgram_.load(std::memory_order_relaxed), nullptr);
    root.setProperty("editorW", savedEditorW_.load(std::memory_order_relaxed), nullptr);
    root.setProperty("editorH", savedEditorH_.load(std::memory_order_relaxed), nullptr);

    root.addChild(apvts_.copyState(), -1, nullptr);
    midiCc_.writeState(root);
    if (auto extXml = extSettings_.toXml()) root.addChild(juce::ValueTree::fromXml(*extXml), -1, nullptr);
    if (auto abXml = abSlots_.toXml()) root.addChild(juce::ValueTree::fromXml(*abXml), -1, nullptr);

    int fw = 0;
    double masterVol = 0.85;
    bool memProtect = true;
    bool clkSync = false;
    std::string tauntekPath, stockPath, slavePath;
    tauntekPath.reserve(256);
    stockPath.reserve(256);
    slavePath.reserve(256);
    std::array<uint8_t, 8192> nv{};
    auto snap = std::make_unique<sx240::Sx240Board::MachineSnapshot>();
    bool hasSnap = false;
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        drainUiCommandsLocked();
        syncChangedApvtsRtLocked();
        if (board_.isReady() && (btnSeqCount_ > 0 || seqHolding_ || ccCount_ > 0)) {
            int remainUs = 250000;
            while (remainUs > 0 && (btnSeqCount_ > 0 || seqHolding_ || ccCount_ > 0)) {
                const int s = std::min(remainUs, 1000);
                pumpDeferredActionsLocked(s, true);
                board_.stepMicroseconds(s);
                remainUs -= s;
            }
            for (int i = 0; i < 20; ++i) board_.stepMicroseconds(1000);
        }

        fw = int(activeFirmware_);
        masterVol = double(analog_.masterVolume());
        memProtect = board_.isMemoryProtectReleased();
        clkSync = hostClockSync_;
        tauntekPath = tauntekRomPath_;
        stockPath = stockRomPath_;
        slavePath = slaveRomPath_;
        nv = board_.nvram();
        hasSnap = board_.isReady();
        if (hasSnap) {
            *snap = board_.saveSnapshot();
        }
    }

    root.setProperty("firmware", fw, nullptr);
    root.setProperty("masterVol", masterVol, nullptr);
    root.setProperty("memProtect", memProtect, nullptr);
    root.setProperty("hostClockSync", clkSync, nullptr);
    root.setProperty("tauntekRomPath", juce::String(tauntekPath), nullptr);
    root.setProperty("stockRomPath", juce::String(stockPath), nullptr);
    root.setProperty("slaveRomPath", juce::String(slavePath), nullptr);
    root.setProperty("nvramB64", juce::Base64::toBase64(nv.data(), nv.size()), nullptr);
    if (hasSnap) {
        root.setProperty("machineSnapB64", juce::Base64::toBase64(snap.get(), sizeof(*snap)), nullptr);
    }

    if (auto xml = root.createXml()) {
        copyXmlToBinary(*xml, destData);
    }
}

void OpenAmSx240Processor::setStateInformation(const void* data, int sizeInBytes) {
    if (lastSession_.shouldIgnoreIncomingState()) return;
    if (!data || sizeInBytes < 12) return;

    auto restoreBoardLocked = [this](int fw, const sx240::Sx240Board::MachineSnapshot* snapPtr) {
        const FirmwareVariant targetFw = (fw == 1 && !stockMasterRom_.empty())
                                       ? FirmwareVariant::Stock : FirmwareVariant::Tauntek;
        const auto& mRom = (targetFw == FirmwareVariant::Stock) ? stockMasterRom_ : tauntekMasterRom_;
        if (mRom.empty() || slaveRom_.empty()) return;
        const bool needRom = !board_.isReady() || activeFirmware_ != targetFw;
        if (snapPtr != nullptr && !needRom) {
            board_.loadSnapshot(*snapPtr);
            return;
        }
        activeFirmware_ = targetFw;
        if (snapPtr != nullptr) {
            board_.loadRomsWithSnapshot(mRom.data(), mRom.size(), slaveRom_.data(), slaveRom_.size(), *snapPtr);
            return;
        }
        board_.loadRoms(mRom.data(), mRom.size(), slaveRom_.data(), slaveRom_.size());
    };

    // 1. Clean v3 XML state (<OpenSX240State>)
    if (auto xml = getXmlFromBinary(data, sizeInBytes)) {
        if (xml->hasTagName("OpenSX240State")) {
            const auto root = juce::ValueTree::fromXml(*xml);
            if (!root.isValid()) return;
            {
                auto suppressDirty = lastSession_.suppressMarkingDirty();
                const bool prevLock = extSettings_.rt.lockMasterSection;
                const float prevDb = extSettings_.rt.masterVolumeDb;
                const int prevLim = extSettings_.rt.limiterMode;
                const float prevCeil = extSettings_.rt.limiterCeilingDb;
                float prevMasterVolNorm = 0.0f;
                bool hasPrevMasterVol = false;
                if (prevLock) {
                    if (auto* p = apvts_.getParameter("master_vol")) {
                        prevMasterVolNorm = p->getValue();
                        hasPrevMasterVol = true;
                    }
                }
                restoringState_.store(true, std::memory_order_release);
                if (auto paramsTree = root.getChildWithName(apvts_.state.getType()); paramsTree.isValid()) {
                    apvts_.replaceState(paramsTree.createCopy());
                    snapBoolParameters(*this);
                    const auto paramsXml = paramsTree.createXml();
                    suite::resetMissingUnisonParams(apvts_, paramsXml.get());
                    if (prevLock && hasPrevMasterVol) {
                        if (auto* p = apvts_.getParameter("master_vol"))
                            p->setValueNotifyingHost(prevMasterVolNorm);
                    }
                } else {
                    suite::resetMissingUnisonParams(apvts_, nullptr);
                }
                restoringState_.store(false, std::memory_order_release);

                midiCc_.restoreState(root);
                if (auto extTree = root.getChildWithName("OpenAMExtendedSettings"); extTree.isValid()) {
                    if (auto extXml = extTree.createXml()) {
                        extSettings_.fromXml(extXml.get());
                        if (prevLock) {
                            extSettings_.rt.lockMasterSection = true;
                            extSettings_.rt.masterVolumeDb = prevDb;
                            extSettings_.rt.limiterMode = prevLim;
                            extSettings_.rt.limiterCeilingDb = prevCeil;
                        }
                        rtSettingsBuf_.publish(extSettings_.rt);
                        updateLatencyOnMessageThread();
                    }
                }
                if (auto abTree = root.getChildWithName("OpenAMAbCompare"); abTree.isValid()) {
                    if (auto abXml = abTree.createXml()) abSlots_.fromXml(abXml.get());
                }

                savedEditorW_.store(int(root.getProperty("editorW", 0)), std::memory_order_relaxed);
                savedEditorH_.store(int(root.getProperty("editorH", 0)), std::memory_order_relaxed);

                const juce::String savedTauntek = root.getProperty("tauntekRomPath", "").toString();
                const juce::String savedStock = root.getProperty("stockRomPath", "").toString();
                const juce::String savedSlave = root.getProperty("slaveRomPath", "").toString();
                if (savedSlave.isNotEmpty() && savedSlave.toStdString() != slaveRomPath_) {
                    juce::File sf(savedSlave);
                    if (sf.existsAsFile()) loadRomsFromFiles({}, sf, false);
                }
                if (savedTauntek.isNotEmpty() && savedTauntek.toStdString() != tauntekRomPath_) {
                    juce::File tf(savedTauntek);
                    if (tf.existsAsFile()) loadRomsFromFiles(tf, {}, false);
                }
                if (savedStock.isNotEmpty() && savedStock.toStdString() != stockRomPath_) {
                    juce::File kf(savedStock);
                    if (kf.existsAsFile()) loadRomsFromFiles(kf, {}, true);
                }

                std::vector<uint8_t> nvBytes, snapBytes;
                base64ToBytes(root.getProperty("nvramB64", "").toString(), nvBytes);
                base64ToBytes(root.getProperty("machineSnapB64", "").toString(), snapBytes);
                const bool hasSnap = (snapBytes.size() == sizeof(sx240::Sx240Board::MachineSnapshot));
                const int fw = int(root.getProperty("firmware", 0));
                const bool memRel = bool(root.getProperty("memProtect", true));
                const bool clkSync = bool(root.getProperty("hostClockSync", false));
                const int restoredProgram = std::clamp<int>(root.getProperty("program", 0), 0, 47);

                std::lock_guard<std::mutex> lock(boardMutex_);
                clearCcQueueLocked();
                releaseButtonSeqLocked();
                clearKeyTrackingLocked();

                currentProgram_.store(restoredProgram, std::memory_order_relaxed);
                if (nvBytes.size() == 8192) board_.setNvram(nvBytes.data(), nvBytes.size());
                board_.setMemoryProtectRelease(memRel);
                analog_.reset();
                unisonEnsemble_.reset();
                refreshLastRtParamsLocked();
                hostClockSync_ = clkSync;

                std::unique_ptr<sx240::Sx240Board::MachineSnapshot> snap;
                if (hasSnap) {
                    snap = std::make_unique<sx240::Sx240Board::MachineSnapshot>();
                    std::memcpy(snap.get(), snapBytes.data(), sizeof(*snap));
                }
                restoreBoardLocked(fw, snap.get());
                syncExtraBoardsFromPrimaryLocked(true);
                publishUiSnapshotLocked();
            }
            patchDirty_.store(false, std::memory_order_relaxed);
            lastSavedBlock_ = capturePatchStateBlock();
            rebuildPatchManagerBanks();
            lastSession_.onExternalStateRestored();
            return;
        }
    }

    // 2. Legacy v1/v2 binary ('SX24') backward-compatible path
    if (sizeInBytes < 20) return;
    juce::MemoryInputStream in(data, size_t(sizeInBytes), false);
    const uint32_t magic = uint32_t(in.readInt());
    const uint32_t ver = uint32_t(in.readInt());
    if (magic != kStateMagic || (ver != kStateVersionV1 && ver != kStateVersionV2)) return;

    const int fw = in.readInt();
    const float vol = in.readFloat();
    const bool memRel = in.readBool();
    const bool clkSync = in.readBool();

    std::array<uint8_t, 8192> nv{};
    if (in.read(nv.data(), int(nv.size())) != int(nv.size())) return;

    int restoredProgram = 0;
    juce::String apvtsXmlStr;
    bool hasSnap = false;
    std::unique_ptr<sx240::Sx240Board::MachineSnapshot> snap;
    if (ver >= kStateVersionV2 && !in.isExhausted()) {
        restoredProgram = std::clamp(in.readInt(), 0, 47);
        apvtsXmlStr = in.readString();
        if (in.readBool()) {
            const int snapSize = in.readInt();
            if (snapSize == int(sizeof(sx240::Sx240Board::MachineSnapshot))) {
                auto tmp = std::make_unique<sx240::Sx240Board::MachineSnapshot>();
                if (in.read(tmp.get(), int(sizeof(*tmp))) == int(sizeof(*tmp))) {
                    snap = std::move(tmp);
                    hasSnap = true;
                }
            }
        }
    }

    {
        auto suppressDirty = lastSession_.suppressMarkingDirty();
        const bool prevLock = extSettings_.rt.lockMasterSection;
        float prevMasterVolNorm = 0.0f;
        bool hasPrevMasterVol = false;
        if (prevLock) {
            if (auto* p = apvts_.getParameter("master_vol")) {
                prevMasterVolNorm = p->getValue();
                hasPrevMasterVol = true;
            }
        }
        restoringState_.store(true, std::memory_order_release);
        bool restoredApvtsXml = false;
        if (apvtsXmlStr.isNotEmpty()) {
            if (auto xml = juce::XmlDocument::parse(apvtsXmlStr)) {
                if (xml->hasTagName(apvts_.state.getType())) {
                    apvts_.replaceState(juce::ValueTree::fromXml(*xml));
                    suite::resetMissingUnisonParams(apvts_, xml.get());
                    restoredApvtsXml = true;
                    if (prevLock && hasPrevMasterVol) {
                        if (auto* p = apvts_.getParameter("master_vol"))
                            p->setValueNotifyingHost(prevMasterVolNorm);
                    }
                }
            }
        }
        if (!restoredApvtsXml) {
            suite::resetMissingUnisonParams(apvts_, nullptr);
        }
        restoringState_.store(false, std::memory_order_release);

        std::lock_guard<std::mutex> lock(boardMutex_);
        clearCcQueueLocked();
        releaseButtonSeqLocked();
        clearKeyTrackingLocked();
        midiCc_.clearPerformance();

        currentProgram_.store(restoredProgram, std::memory_order_relaxed);
        board_.setNvram(nv.data(), nv.size());
        board_.setMemoryProtectRelease(memRel);
        analog_.reset();
        unisonEnsemble_.reset();
        refreshLastRtParamsLocked();
        if (!prevLock && apvtsXmlStr.isEmpty()) {
            for (auto* an : analogs_) an->setMasterVolume(vol);
        }
        hostClockSync_ = clkSync;

        restoreBoardLocked(fw, hasSnap ? snap.get() : nullptr);
        syncExtraBoardsFromPrimaryLocked(true);
        publishUiSnapshotLocked();
    }
    rebuildPatchManagerBanks();
    lastSession_.onExternalStateRestored();
}

void OpenAmSx240Processor::uiSetPanelButton(int row, int bit, bool pressed) {
    UiCmd cmd;
    cmd.type = CmdType::PanelButton;
    cmd.arg1 = row;
    cmd.arg2 = bit;
    cmd.arg3 = pressed ? 1 : 0;
    pushUiCmd(cmd);
    if (!pressed) {
        updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
        lastSession_.markDirty();
    }
}

void OpenAmSx240Processor::uiPressPanelButton(int row, int bit, int holdMs) {
    UiCmd cmd;
    cmd.type = CmdType::PanelPress;
    cmd.arg1 = row;
    cmd.arg2 = bit;
    cmd.arg3 = holdMs;
    pushUiCmd(cmd);
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiQueueWheel(int steps) {
    UiCmd cmd;
    cmd.type = CmdType::WheelDelta;
    cmd.arg1 = steps;
    pushUiCmd(cmd);
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSetPitchBendLever(float val) {
    UiCmd cmd;
    cmd.type = CmdType::PitchBend;
    cmd.farg = std::clamp(val, -1.0f, 1.0f);
    pushUiCmd(cmd);
}

void OpenAmSx240Processor::uiSetModWheel(float val) {
    UiCmd cmd;
    cmd.type = CmdType::ModWheel;
    cmd.farg = std::clamp(val, 0.0f, 1.0f);
    pushUiCmd(cmd);
}

void OpenAmSx240Processor::uiSetKey(int key0to60, bool down) {
    if (key0to60 < 0 || key0to60 >= 61) return;
    UiCmd cmd;
    cmd.type = CmdType::KeyState;
    cmd.arg1 = key0to60;
    cmd.arg2 = down ? 1 : 0;
    pushUiCmd(cmd);
}

void OpenAmSx240Processor::uiSetMemoryProtectRelease(bool writeEnabled) {
    UiCmd cmd;
    cmd.type = CmdType::MemProtect;
    cmd.arg1 = writeEnabled ? 1 : 0;
    pushUiCmd(cmd);
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSetHostClockSync(bool enabled) {
    UiCmd cmd;
    cmd.type = CmdType::HostClockSync;
    cmd.arg1 = enabled ? 1 : 0;
    pushUiCmd(cmd);
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSetMasterVolume(float vol) {
    if (auto* p = apvts_.getParameter("master_vol"))
        p->setValueNotifyingHost(p->convertTo0to1(std::clamp(vol, 0.0f, 1.25f)));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSetLowerVolume(float vol) {
    if (auto* p = apvts_.getParameter("lower_vol"))
        p->setValueNotifyingHost(p->convertTo0to1(std::clamp(vol, 0.0f, 1.0f)));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSelectProgram(int prog0to47) {
    prog0to47 = std::clamp(prog0to47, 0, 47);
    currentProgram_.store(prog0to47, std::memory_order_relaxed);
    UiCmd cmd;
    cmd.type = CmdType::ProgramChange;
    cmd.arg1 = prog0to47;
    pushUiCmd(cmd);
    updateHostDisplay(ChangeDetails().withProgramChanged(true).withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSelectParamMatrixCell(int targetIdx0to41) {
    if (targetIdx0to41 < 0 || targetIdx0to41 >= 42) return;
    UiCmd cmd;
    cmd.type = CmdType::ParamCell;
    cmd.arg1 = targetIdx0to41;
    pushUiCmd(cmd);
}

void OpenAmSx240Processor::uiSwitchFirmware(FirmwareVariant variant) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        const auto& mRom = (variant == FirmwareVariant::Stock) ? stockMasterRom_ : tauntekMasterRom_;
        if (mRom.empty() || slaveRom_.empty()) return;
        activeFirmware_ = variant;
        board_.loadRoms(mRom.data(), mRom.size(), slaveRom_.data(), slaveRom_.size());
        analog_.reset();
        clearKeyTrackingLocked();
        syncExtraBoardsFromPrimaryLocked(true);
        romSha256_ = suite::sha256Hex(mRom.data(), mRom.size());
        romCrc32_ = juce::String::formatted("0x%08X", suite::crc32(mRom.data(), mRom.size())).toStdString();
        statusText_ = (activeFirmware_ == FirmwareVariant::Tauntek)
                    ? "TAUNTEK OS + SLAVE READY" : "STOCK 1984 OS READY";
        publishUiSnapshotLocked();
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiReboot(bool coldReset) {
    // Execute 2.1s dual-8031 boot sequence off the audio thread so processBlock() never stalls!
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        if (board_.isReady()) {
            board_.reset(coldReset);
            analog_.reset();
            clearKeyTrackingLocked();
            syncExtraBoardsFromPrimaryLocked(false);
            publishUiSnapshotLocked();
        }
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::allNotesOff() {
    UiCmd cmd;
    cmd.type = CmdType::Panic;
    pushUiCmd(cmd);
}

void OpenAmSx240Processor::copyUpperToLower() {
    UiCmd cmd;
    cmd.type = CmdType::CopyUpperToLower;
    if (!pushUiCmd(cmd)) {
        std::lock_guard<std::mutex> lock(boardMutex_);
        for (auto* brd : boards_) brd->copyUpperToLower();
    }
    lastSession_.markDirty();
}

void OpenAmSx240Processor::copyLowerToUpper() {
    UiCmd cmd;
    cmd.type = CmdType::CopyLowerToUpper;
    if (!pushUiCmd(cmd)) {
        std::lock_guard<std::mutex> lock(boardMutex_);
        for (auto* brd : boards_) brd->copyLowerToUpper();
    }
    lastSession_.markDirty();
}

void OpenAmSx240Processor::swapUpperLower() {
    UiCmd cmd;
    cmd.type = CmdType::SwapUpperLower;
    if (!pushUiCmd(cmd)) {
        std::lock_guard<std::mutex> lock(boardMutex_);
        for (auto* brd : boards_) brd->swapUpperLower();
    }
    lastSession_.markDirty();
}

void OpenAmSx240Processor::publishUiSnapshotLocked() {
    UiSnapshotPod pod;
    pod.panel = board_.panelState();
    if (board_.isReady()) {
        board_.decodeVfdAsciiFixed(pod.vfdAscii, sizeof(pod.vfdAscii));
    } else {
        std::strncpy(pod.vfdAscii, "NO ROM  ", sizeof(pod.vfdAscii) - 1);
        pod.vfdAscii[sizeof(pod.vfdAscii) - 1] = '\0';
    }
    pod.activeParamIdx = board_.activeParamMatrixIndex();
    uint32_t combinedMask = uint32_t(analog_.activeVoiceMask());
    for (int b = 1; b < kBoardCount; ++b) {
        if (boardAwake_[size_t(b)]) {
            combinedMask |= uint32_t(analogs_[size_t(b)]->activeVoiceMask()) << (b * kVoicesPerBoard);
        }
    }
    pod.activeVoices = combinedMask;
    pod.lowerVoiceMask = analog_.lowerVoiceMask();
    for (int v = 0; v < 8; ++v) {
        float env = analog_.voiceEnvLevel(v);
        for (int b = 1; b < kBoardCount; ++b) {
            if (boardAwake_[size_t(b)]) env = std::max(env, analogs_[size_t(b)]->voiceEnvLevel(v));
        }
        pod.voiceEnvs[size_t(v)] = env;
    }
    for (int i = 0; i < 128; ++i) {
        const size_t idx = size_t((scopePos_ + i) & 127);
        pod.scopeL[size_t(i)] = scopeL_[idx];
        pod.scopeR[size_t(i)] = scopeR_[idx];
    }
    pod.romsLoaded = board_.isReady();
    pod.hasStockRom = !stockMasterRom_.empty();
    pod.memProtectRelease = board_.isMemoryProtectReleased();
    pod.hostClockSync = hostClockSync_;
    pod.firmware = int(activeFirmware_);
    pod.pitchBendLever = board_.pitchBendLever();
    pod.modWheel = modWheel_;
    pod.masterVolume = analog_.masterVolume();
    pod.lowerVolume = analog_.lowerVolume();
    pod.peakL = lastPeakL_;
    pod.peakR = lastPeakR_;
    pod.limiterGrDb = safetyLimiter_.gainReductionDb();
    pod.clipped = safetyLimiter_.clipped();
    pod.cpuLoadPct = lastCpuPct_;
    // Reflect front-panel Bank A-F + 1-8 patch switches from live hardware LEDs into currentProgram_.
    if (board_.isReady() && btnSeqCount_ == 0 && !seqHolding_) {
        const uint8_t bankBits = uint8_t(pod.panel.panelLeds[3] & 0xFCu);
        const uint8_t slotBits = pod.panel.panelLeds[4];
        if (bankBits != 0 && (bankBits & uint8_t(bankBits - 1u)) == 0 &&
            slotBits != 0 && (slotBits & uint8_t(slotBits - 1u)) == 0) {
            int bank = -1;
            int slot = -1;
            for (int i = 0; i < 6; ++i) {
                if (bankBits == uint8_t(1u << (7 - i))) { bank = i; break; }
            }
            for (int i = 0; i < 8; ++i) {
                if (slotBits == uint8_t(1u << (7 - i))) { slot = i; break; }
            }
            if (bank >= 0 && slot >= 0) {
                const int hwProg = bank * 8 + slot;
                if (lastObservedHwProg_ >= 0 && hwProg != lastObservedHwProg_)
                    currentProgram_.store(hwProg, std::memory_order_relaxed);
                lastObservedHwProg_ = hwProg;
            }
        }
    }
    pod.currentProgram = currentProgram_.load(std::memory_order_relaxed);
    for (size_t k = 0; k < 61; ++k) pod.keysDown[k] = uiKeys_[k] || midiKeys_[k];
    copyCStr(pod.statusText, statusText_);
    snapPodBuf_.publish(pod);

    const uint32_t namesRev = board_.patchNamesRevision();
    if (namesRev != lastPublishedNamesRev_) {
        lastPublishedNamesRev_ = namesRev;
        auto& namesSlot = patchNamesBuf_.writeSlot();
        board_.readAllPatchNames(namesSlot.names);
        patchNamesBuf_.publish();
    }

    auto& apSlot = activePatchBuf_.writeSlot();
    apSlot.valid = board_.isReady();
    apSlot.ccIdle = (ccCount_ == 0 && ccCooldownUs_ == 0 && btnSeqCount_ == 0 && !seqHolding_);
    if (apSlot.valid) {
        board_.getActivePatchBuffers(apSlot.upper.data(), apSlot.lower.data(), apSlot.modeByte);
    }
    activePatchBuf_.publish();
}

OpenAmSx240Processor::UiSnapshot OpenAmSx240Processor::getUiSnapshot() const {
    const auto pod = snapPodBuf_.read();
    UiSnapshot snap;
    snap.panel = pod.panel;
    snap.vfdAscii = pod.vfdAscii;
    snap.activeParamIdx = pod.activeParamIdx;
    snap.activeVoices = pod.activeVoices;
    snap.lowerVoiceMask = pod.lowerVoiceMask;
    snap.voiceEnvs = pod.voiceEnvs;
    snap.scopeL = pod.scopeL;
    snap.scopeR = pod.scopeR;
    snap.romsLoaded = pod.romsLoaded;
    snap.hasStockRom = pod.hasStockRom;
    snap.memProtectRelease = pod.memProtectRelease;
    snap.hostClockSync = pod.hostClockSync;
    snap.firmware = static_cast<FirmwareVariant>(pod.firmware);
    snap.pitchBendLever = pod.pitchBendLever;
    snap.modWheel = pod.modWheel;
    snap.masterVolume = pod.masterVolume;
    snap.lowerVolume = pod.lowerVolume;
    snap.peakL = pod.peakL;
    snap.peakR = pod.peakR;
    snap.limiterGrDb = pod.limiterGrDb;
    snap.clipped = pod.clipped;
    snap.cpuLoadPct = pod.cpuLoadPct;
    snap.currentProgram = pod.currentProgram;
    snap.keysDown = pod.keysDown;
    snap.statusText = pod.statusText;
    return snap;
}

std::vector<std::string> OpenAmSx240Processor::getAllPatchNames() const {
    PatchNamesPod pod;
    {
        std::lock_guard<std::mutex> lock(patchNamesReadMutex_);
        pod = patchNamesBuf_.read();
    }
    std::vector<std::string> names;
    names.reserve(48);
    for (int p = 0; p < 48; ++p) {
        pod.names[size_t(p)][8] = '\0';
        names.emplace_back(pod.names[size_t(p)].data());
    }
    return names;
}

void OpenAmSx240Processor::runIdleUiCycles(int milliseconds) {
    std::lock_guard<std::mutex> lock(boardMutex_);
    drainUiCommandsLocked();
    syncChangedApvtsRtLocked();
    if (!board_.isReady()) return;
    int remain = milliseconds * 1000;
    while (remain > 0) {
        const int s = std::min(remain, 1000);
        pumpDeferredActionsLocked(s, true);
        board_.stepMicroseconds(s);
        for (int b = 1; b < kBoardCount; ++b) {
            if (boardAwake_[size_t(b)]) boards_[size_t(b)]->stepMicroseconds(s);
        }
        remain -= s;
    }
    syncLiveBoard0EditsLocked();
    publishUiSnapshotLocked();
}

size_t OpenAmSx240Processor::pendingCcQueueSizeForTesting() const {
    std::lock_guard<std::mutex> lock(boardMutex_);
    return ccCount_;
}

bool OpenAmSx240Processor::isBoardAwakeForTesting(int boardIndex) const {
    std::lock_guard<std::mutex> lock(boardMutex_);
    if (boardIndex < 0 || boardIndex >= kBoardCount) return false;
    return boardAwake_[size_t(boardIndex)];
}

int OpenAmSx240Processor::noteBoardOwnerForTesting(int ch0to15, int note0to127) const {
    std::lock_guard<std::mutex> lock(boardMutex_);
    if (ch0to15 < 0 || ch0to15 >= 16 || note0to127 < 0 || note0to127 >= 128) return -1;
    return int(noteBoardOwner_[size_t(ch0to15 * 128 + note0to127)]);
}

void OpenAmSx240Processor::applyExtendedSettings(const suite::ExtendedSettings& next) {
    extSettings_ = next;
    rtSettingsBuf_.publish(extSettings_.rt);
    updateLatencyOnMessageThread();
    lastSession_.markDirty();
}

suite::HardwareRomInfo OpenAmSx240Processor::buildHardwareRomInfo() const {
    std::lock_guard<std::mutex> lock(boardMutex_);
    suite::HardwareRomInfo info;
    info.isHardwareEmulator = true;
    info.expectedFiles = "sx240mst.bin (16 KB Tauntek/Stock Master) + sx240slv.bin (8 KB Slave)";
    info.loadedPath = juce::String(activeFirmware_ == FirmwareVariant::Stock ? stockRomPath_ : tauntekRomPath_);
    info.sha256 = juce::String(romSha256_);
    info.crc32Hex = juce::String(romCrc32_);
    info.firmwareRevision = juce::String(statusText_);
    info.dspTelemetry = juce::String("3x Dual Intel P8031AH + 24x SSM2044 + ST-17 BBD | CPU ")
                        + juce::String(lastCpuPct_, 1) + "%";
    return info;
}

void OpenAmSx240Processor::rebuildPatchManagerBanks() {
    std::vector<suite::BankRecord> banks;
    banks.push_back(buildSysexBank(kBundledBankId, kBundledBankName, bundledBankABytes(), 0));
    const int nvramIdx = int(banks.size());
    const auto names = getAllPatchNames();
    {
        suite::BankRecord b;
        b.id = "hw_nvram";
        b.name = "SX-240 NVRAM (Banks A-F)";
        b.kind = suite::BankKind::HardwareRom;
        b.readOnly = false;
        b.originalIndex = nvramIdx;
        b.patches.reserve(48);
        for (int p = 0; p < 48; ++p) {
            suite::PatchRecord r;
            const char bankCh = char('A' + (p / 8));
            const int num = (p % 8) + 1;
            r.uri = "hw_nvram::" + juce::String(p).paddedLeft('0', 2);
            r.bankId = b.id;
            r.bankIndex = nvramIdx;
            r.slotIndex = p;
            const juce::String rawName = juce::String(names[size_t(p)]).trim();
            r.name = juce::String::formatted("%c-%d ", bankCh, num) + (rawName.isNotEmpty() ? rawName : "INIT");
            r.stdCategory = suite::mapNativeCategoryToStandard({}, r.name);
            r.readOnly = false;
            r.contentHash = suite::fnv1a64(r.name.toRawUTF8(), r.name.getNumBytesAsUTF8());
            b.patches.push_back(std::move(r));
        }
        banks.push_back(std::move(b));
    }

    std::vector<uint8_t> factBytes;
    std::string factName;
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        factBytes = factorySyxBytes_;
        factName = factorySyxName_;
    }
    if (!factBytes.empty()) {
        banks.push_back(buildSysexBank(kFactorySx240BankId,
                                       "SX-240 Factory (" + juce::String(factName) + ")",
                                       { factBytes.data(), factBytes.size() },
                                       int(banks.size())));
    }

    auto scanUserFolder = [&](const juce::String& bankId, const juce::String& bankName, const juce::File& folder,
                              int idx, bool readOnly = false, bool recursive = true) {
        suite::BankRecord b;
        b.id = bankId;
        b.name = bankName;
        b.kind = suite::BankKind::User;
        b.readOnly = readOnly;
        b.originalIndex = idx;
        b.folderPath = folder;
        const auto files = suite::PatchBankManager::collectPatchFiles(
            folder, ".sx240patch;.syx;.xml", patchManager_.zipCacheDirectory(), recursive);
        int slot = 0;
        for (const auto& f : files) {
            suite::PatchRecord rec;
            rec.uri = bankId + "::" + f.getFileNameWithoutExtension();
            rec.bankId = bankId;
            rec.bankIndex = idx;
            rec.slotIndex = slot++;
            rec.name = f.getFileNameWithoutExtension();
            rec.stdCategory = suite::mapNativeCategoryToStandard({}, rec.name);
            rec.readOnly = readOnly;
            rec.sourceFile = f;
            juce::MemoryBlock bytes;
            if (f.loadFileAsData(bytes) && bytes.getSize() > 0) {
                rec.contentHash = suite::fnv1a64(bytes.getData(), bytes.getSize());
            }
            b.patches.push_back(std::move(rec));
        }
        banks.push_back(std::move(b));
    };

    scanUserFolder("user_default", "User Patches", userBanksRoot_.getChildFile("User"), int(banks.size()));
    if (userBanksRoot_.isDirectory()) {
        const auto rootFiles = suite::PatchBankManager::collectPatchFiles(
            userBanksRoot_, ".sx240patch;.syx;.xml", patchManager_.zipCacheDirectory(), false);
        if (!rootFiles.empty()) {
            scanUserFolder("user_root", "UserBanks Root", userBanksRoot_, int(banks.size()), false, false);
        }
        for (const auto& sub : userBanksRoot_.findChildFiles(juce::File::findDirectories, false)) {
            if (sub.isSymbolicLink() || sub.getFileName() == "User") continue;
            scanUserFolder("user_" + sub.getFileName(), sub.getFileName(), sub, int(banks.size()));
        }
    }
    for (const auto& src : patchManager_.externalSources()) {
        if (!src.enabled) continue;
        const juce::File target(src.path);
        if (!target.exists()) continue;
        scanUserFolder("ext_" + src.id, target.getFileNameWithoutExtension(), target, int(banks.size()), true, true);
    }
    patchManager_.setBanks(std::move(banks));
}

bool OpenAmSx240Processor::loadSinglePatchFromSysexBank(const uint8_t* data, size_t size, int slotIndex) {
    if (data == nullptr || slotIndex < 0 || slotIndex >= sx240::Sx240Board::kNumPatches
        || size_t(slotIndex + 1) * sx240::Sx240Board::kPatchFrameBytes > size) {
        return false;
    }

    std::array<uint8_t, sx240::Sx240Board::kPatchFrameBytes> frame{};
    std::memcpy(frame.data(), data + size_t(slotIndex) * frame.size(), frame.size());
    std::array<uint8_t, sx240::Sx240Board::kPatchBytes> patch70{};
    if (!sx240::Sx240Board::unpackPatchSysexFrame(frame.data(), frame.size(), patch70.data())) {
        return false;
    }

    // Retarget only the active slot so the user's other 47 NVRAM slots remain untouched;
    // SX-240 SysEx has no wire checksum, so rewriting frame[4] preserves patch checksum u[0x45].
    const int targetSlot = std::clamp(currentProgram_.load(std::memory_order_relaxed),
                                      0, sx240::Sx240Board::kNumPatches - 1);
    frame[4] = uint8_t(targetSlot);
    const juce::String decoded = juce::String(sx240::Sx240Board::decodePatchName(patch70.data())).trim();
    const std::string patchName = (decoded.isNotEmpty() ? decoded : juce::String("INIT")).toStdString();
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        if (board_.loadSysexToNvram(frame.data(), frame.size()) <= 0) {
            return false;
        }
        for (int b = 1; b < kBoardCount; ++b) {
            boards_[size_t(b)]->loadSysexToNvram(frame.data(), frame.size());
            if (!boardAwake_[size_t(b)]) boardSyncDirty_[size_t(b)] = true;
        }
        statusText_ = board_.isReady()
            ? ("LOADED PATCH: " + patchName)
            : ("STAGED PATCH: " + patchName + " (LOAD ROMS)");
        publishUiSnapshotLocked();
    }

    uiSelectProgram(targetSlot);
    return true;
}

bool OpenAmSx240Processor::loadPatchRecord(const suite::PatchRecord& rec) {
    if (rec.bankId == kBundledBankId || rec.bankId == kFactorySx240BankId) {
        bool loaded = false;
        if (rec.bankId == kBundledBankId) {
            const auto bytes = bundledBankABytes();
            loaded = loadSinglePatchFromSysexBank(bytes.data, bytes.size, rec.slotIndex);
        } else {
            std::vector<uint8_t> factBytes;
            {
                std::lock_guard<std::mutex> lock(boardMutex_);
                factBytes = factorySyxBytes_;
            }
            loaded = loadSinglePatchFromSysexBank(factBytes.data(), factBytes.size(), rec.slotIndex);
        }
        if (!loaded) return false;
        patchManager_.recordRecent(rec.uri);
        patchDirty_.store(false, std::memory_order_relaxed);
        rebuildPatchManagerBanks();
        return true;
    }
    if (rec.bankId == "hw_nvram" && rec.slotIndex >= 0 && rec.slotIndex < 48) {
        uiSelectProgram(rec.slotIndex);
        patchManager_.recordRecent(rec.uri);
        patchDirty_.store(false, std::memory_order_relaxed);
        return true;
    }
    if (rec.sourceFile.existsAsFile()) {
        if (rec.sourceFile.hasFileExtension(".syx")) {
            if (loadSysexFile(rec.sourceFile)) {
                patchManager_.recordRecent(rec.uri);
                return true;
            }
            return false;
        }
        juce::MemoryBlock mb;
        if (rec.sourceFile.loadFileAsData(mb) && mb.getSize() > 0) {
            applyPatchStateBlock(mb, true);
            patchManager_.recordRecent(rec.uri);
            patchDirty_.store(false, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

juce::MemoryBlock OpenAmSx240Processor::capturePatchStateBlock() {
    juce::MemoryBlock mb;
    auto root = std::make_unique<juce::XmlElement>("SX240Patch");
    root->setAttribute("program", currentProgram_.load(std::memory_order_relaxed));
    if (auto px = apvts_.copyState().createXml()) root->addChildElement(px.release());
    ActivePatchPod ap;
    {
        std::lock_guard<std::mutex> lock(activePatchReadMutex_);
        ap = activePatchBuf_.read();
    }
    if (ap.valid) {
        root->setAttribute("upperB64", juce::Base64::toBase64(ap.upper.data(), ap.upper.size()));
        root->setAttribute("lowerB64", juce::Base64::toBase64(ap.lower.data(), ap.lower.size()));
        root->setAttribute("modeByte", int(ap.modeByte));
    }
    copyXmlToBinary(*root, mb);
    return mb;
}

void OpenAmSx240Processor::applyPatchStateBlock(const juce::MemoryBlock& mb, bool preserveLocked) {
    if (mb.getSize() == 0) return;
    auto root = getXmlFromBinary(mb.getData(), int(mb.getSize()));
    if (!root) return;

    std::vector<std::pair<juce::String, float>> lockedVals;
    if (preserveLocked) {
        for (auto* p : getParameters()) {
            auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(p);
            if (!ranged) continue;
            const auto id = ranged->getParameterID();
            if (midiCc_.isLocked(id) || (extSettings_.rt.lockMasterSection && id == "master_vol")) {
                lockedVals.emplace_back(id, ranged->getValue());
            }
        }
    }
    if (auto* px = root->getChildByName(apvts_.state.getType())) {
        restoringState_.store(true, std::memory_order_release);
        apvts_.replaceState(juce::ValueTree::fromXml(*px));
        snapBoolParameters(*this);
        suite::resetMissingUnisonParams(apvts_, px);
        for (const auto& [id, normVal] : lockedVals) {
            if (auto* p = apvts_.getParameter(id)) {
                p->setValueNotifyingHost(normVal);
            }
        }
        restoringState_.store(false, std::memory_order_release);
    }

    const int prevProg = currentProgram_.load(std::memory_order_relaxed);
    const int prog = std::clamp(root->getIntAttribute("program", prevProg), 0, 47);
    currentProgram_.store(prog, std::memory_order_relaxed);

    std::vector<uint8_t> upperBytes, lowerBytes;
    const bool hasUpper = base64ToBytes(root->getStringAttribute("upperB64"), upperBytes) && upperBytes.size() == 70;
    const bool hasLower = base64ToBytes(root->getStringAttribute("lowerB64"), lowerBytes) && lowerBytes.size() == 70;
    const bool hasMode = root->hasAttribute("modeByte");
    const uint8_t modeByte = uint8_t(root->getIntAttribute("modeByte", 0) & 0xFF);

    std::lock_guard<std::mutex> lock(boardMutex_);
    if (hasUpper || hasLower) {
        for (auto* brd : boards_) {
            brd->setActivePatchBuffers(hasUpper ? upperBytes.data() : nullptr,
                                       hasLower ? lowerBytes.data() : nullptr,
                                       modeByte, hasMode);
        }
        if (hasMode) {
            for (int b = 1; b < kBoardCount; ++b) {
                if (!boardAwake_[size_t(b)]) boardSyncDirty_[size_t(b)] = true;
            }
        }
        refreshLastRtParamsLocked();
        const uint8_t ch = board_.activeMidiChannel();
        for (const auto& [id, normVal] : lockedVals) {
            (void)normVal;
            for (const auto& p : kCcParams) {
                if (id == p.id) {
                    enqueuePacedCcLocked(p.cc, toTauntekCcValue(p, midiCc_.valueFor(p.id)), ch);
                    break;
                }
            }
        }
        publishUiSnapshotLocked();
        return;
    }

    syncChangedApvtsRtLocked();
    if (prog != prevProg) {
        queueProgramSelectStepsLocked(prog);
    }
    publishUiSnapshotLocked();
}

bool OpenAmSx240Processor::saveCurrentPatchToUserBank(const juce::String& name, const juce::String& bankId, const juce::String& category) {
    juce::File folder = userBanksRoot_.getChildFile("User");
    juce::String actualBankId = "user_default";
    for (const auto& b : patchManager_.banks()) {
        if (b.id == bankId && b.kind == suite::BankKind::User && b.folderPath.getFullPathName().isNotEmpty()) {
            folder = b.folderPath;
            actualBankId = b.id;
            break;
        }
    }
    folder.createDirectory();
    const auto safe = juce::File::createLegalFileName(name.trim().isEmpty() ? "Untitled" : name.trim());
    const juce::File dst = folder.getChildFile(safe + ".sx240patch");
    const auto mb = capturePatchStateBlock();
    if (!dst.replaceWithData(mb.getData(), mb.getSize())) return false;
    lastSavedBlock_ = mb;
    patchDirty_.store(false, std::memory_order_relaxed);
    rebuildPatchManagerBanks();
    if (category.isNotEmpty()) {
        const juce::String uri = actualBankId + "::" + safe;
        auto meta = patchManager_.metadataFor(uri);
        meta.customCategory = category;
        patchManager_.setMetadata(uri, meta);
    }
    lastSession_.markDirty();
    return true;
}

bool OpenAmSx240Processor::revertToSavedPatch() {
    if (lastSavedBlock_.getSize() == 0) return false;
    applyPatchStateBlock(lastSavedBlock_, false);
    patchDirty_.store(false, std::memory_order_relaxed);
    return true;
}

void OpenAmSx240Processor::initPatch() {
    for (const auto& p : kCcParams) {
        if (midiCc_.isLocked(p.id)) continue;
        if (auto* param = apvts_.getParameter(p.id)) {
            param->setValueNotifyingHost(param->convertTo0to1(float(p.defVal)));
        }
    }
    pushUndoSnapshot("Init");
    lastSession_.markDirty();
}

void OpenAmSx240Processor::mutateCurrentPatch(float amount01) {
    suite::PatchBankManager::mutateApvtsParameters(
        apvts_, amount01,
        [this](const juce::String& id) { return midiCc_.isLocked(id); },
        [](const juce::String& id) { return id == "master_vol" || id == "lower_vol" || id.startsWith("openam_unison_"); },
        static_cast<uint32_t>(juce::Time::getMillisecondCounter()));
    pushUndoSnapshot("Mutate");
    lastSession_.markDirty();
}

void OpenAmSx240Processor::copyPatchToClipboard() {
    clipboardBlock_ = capturePatchStateBlock();
}

bool OpenAmSx240Processor::pastePatchFromClipboard() {
    if (clipboardBlock_.getSize() == 0) return false;
    applyPatchStateBlock(clipboardBlock_, true);
    pushUndoSnapshot("Paste");
    lastSession_.markDirty();
    return true;
}

bool OpenAmSx240Processor::importPatchFile(const juce::File& file) {
    if (!file.existsAsFile()) return false;
    const auto ext = file.getFileExtension().toLowerCase();
    if (ext == ".syx") return loadSysexFile(file);
    if (ext == ".sx240patch" || ext == ".xml") {
        juce::MemoryBlock mb;
        if (file.loadFileAsData(mb) && mb.getSize() > 0) {
            applyPatchStateBlock(mb, true);
            return true;
        }
        return false;
    }
    if (ext == ".bin" || ext == ".rom") {
        const auto sz = file.getSize();
        if (sz == 8192) return loadRomsFromFiles({}, file, false);
        if (sz == 16384 || sz == 32768) {
            const bool looksStock = file.getFileName().containsIgnoreCase("stock")
                                 || file.getFileName().containsIgnoreCase("Binary");
            return loadRomsFromFiles(file, {}, looksStock);
        }
    }
    return false;
}

bool OpenAmSx240Processor::exportPatchPackZip(const juce::File& dst) {
    std::vector<juce::File> files;
    if (userBanksRoot_.isDirectory()) {
        for (const auto& f : userBanksRoot_.findChildFiles(juce::File::findFiles, true, "*.sx240patch;*.syx")) {
            files.push_back(f);
        }
    }
    juce::File tmpSyx;
    if (files.empty()) {
        tmpSyx = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sx240_bank.syx");
        if (savePatchesSysexFile(tmpSyx)) files.push_back(tmpSyx);
    }
    const bool ok = suite::PatchBankManager::exportFilesToZip(dst, files);
    if (tmpSyx.existsAsFile()) tmpSyx.deleteFile();
    return ok;
}

bool OpenAmSx240Processor::exportNvramBackup(const juce::File& dst) const {
    std::lock_guard<std::mutex> lock(boardMutex_);
    const auto& nv = board_.nvram();
    return dst.replaceWithData(nv.data(), nv.size());
}

bool OpenAmSx240Processor::importNvramBackup(const juce::File& src) {
    juce::MemoryBlock mb;
    if (!src.loadFileAsData(mb) || mb.getSize() != 8192) return false;
    std::lock_guard<std::mutex> lock(boardMutex_);
    board_.setNvram(static_cast<const uint8_t*>(mb.getData()), mb.getSize());
    if (board_.isReady()) board_.reset(false);
    clearKeyTrackingLocked();
    syncExtraBoardsFromPrimaryLocked(false);
    publishUiSnapshotLocked();
    return true;
}

bool OpenAmSx240Processor::createUserPatchBank(const juce::String& name) {
    const auto safe = juce::File::createLegalFileName(name.trim());
    if (safe.isEmpty()) return false;
    const bool ok = userBanksRoot_.getChildFile(safe).createDirectory().wasOk();
    rebuildPatchManagerBanks();
    return ok;
}

bool OpenAmSx240Processor::renameUserPatchBank(const juce::String& bankId, const juce::String& newName) {
    const auto safe = juce::File::createLegalFileName(newName.trim());
    if (safe.isEmpty()) return false;
    for (const auto& b : patchManager_.banks()) {
        if (b.id == bankId && b.kind == suite::BankKind::User && b.folderPath.isDirectory()) {
            const bool ok = b.folderPath.moveFileTo(b.folderPath.getParentDirectory().getChildFile(safe));
            rebuildPatchManagerBanks();
            return ok;
        }
    }
    return false;
}

bool OpenAmSx240Processor::duplicateUserPatchBank(const juce::String& bankId) {
    for (const auto& b : patchManager_.banks()) {
        if (b.id == bankId && b.kind == suite::BankKind::User && b.folderPath.isDirectory()) {
            const auto dst = b.folderPath.getParentDirectory().getChildFile(b.folderPath.getFileName() + " Copy");
            const bool ok = b.folderPath.copyDirectoryTo(dst);
            rebuildPatchManagerBanks();
            return ok;
        }
    }
    return false;
}

bool OpenAmSx240Processor::deleteUserPatchBank(const juce::String& bankId) {
    if (bankId == "user_default") return false;
    for (const auto& b : patchManager_.banks()) {
        if (b.id == bankId && b.kind == suite::BankKind::User && b.folderPath.isDirectory()) {
            const bool ok = b.folderPath.deleteRecursively();
            rebuildPatchManagerBanks();
            return ok;
        }
    }
    return false;
}

bool OpenAmSx240Processor::performUndo() {
    juce::MemoryBlock mb;
    if (!undo_.undo(mb)) return false;
    applyPatchStateBlock(mb);
    lastSession_.markDirty();
    return true;
}

bool OpenAmSx240Processor::performRedo() {
    juce::MemoryBlock mb;
    if (!undo_.redo(mb)) return false;
    applyPatchStateBlock(mb);
    lastSession_.markDirty();
    return true;
}

void OpenAmSx240Processor::selectAbSlot(int slot) {
    abSlots_.selectSlot(slot,
                        [this]() { return capturePatchStateBlock(); },
                        [this](const juce::MemoryBlock& mb) { applyPatchStateBlock(mb); });
    lastSession_.markDirty();
}

void OpenAmSx240Processor::copyActiveAbSlot() {
    abSlots_.copyActiveToOther([this]() { return capturePatchStateBlock(); });
    lastSession_.markDirty();
}

juce::File OpenAmSx240Processor::renderPreviewWav() {
    const auto dst = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("OpenAM-SX240-Preview.wav");
    constexpr int kRate = 48000;
    constexpr int kTotal = kRate * 2;
    juce::AudioBuffer<float> buf(2, kTotal);
    buf.clear();

    bool ready = false;
    std::unique_ptr<sx240::Sx240Board::MachineSnapshot> snap;
    std::vector<uint8_t> mRom, sRom;
    sx240::AnalogEngine previewAnalog;
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        ready = board_.isReady();
        if (ready) {
            const auto& activeMaster = (activeFirmware_ == FirmwareVariant::Stock && !stockMasterRom_.empty())
                                     ? stockMasterRom_ : tauntekMasterRom_;
            ready = !activeMaster.empty() && !slaveRom_.empty();
            if (ready) {
                snap = std::make_unique<sx240::Sx240Board::MachineSnapshot>(board_.saveSnapshot());
                mRom = activeMaster;
                sRom = slaveRom_;
                previewAnalog = analog_;
            }
        }
    }

    bool renderedHw = false;
    if (ready && snap) {
        auto previewBoard = std::make_unique<sx240::Sx240Board>();
        if (previewBoard->loadRomsWithSnapshot(mRom.data(), mRom.size(), sRom.data(), sRom.size(), *snap)) {
            previewAnalog.setSampleRate(double(kRate));
            static constexpr int kChordKeys[3] = { 24, 28, 31 };
            for (int k : kChordKeys) previewBoard->setKeyState(k, true);
            const double usPerSamp = 1000000.0 / double(kRate);
            double usAcc = 0.0;
            for (int i = 0; i < kTotal; ++i) {
                if (i == kRate) {
                    for (int k : kChordKeys) previewBoard->setKeyState(k, false);
                }
                usAcc += usPerSamp;
                const int s = int(usAcc);
                if (s > 0) {
                    previewBoard->stepMicroseconds(s);
                    usAcc -= double(s);
                }
                const auto hw = previewBoard->getVoiceBoardState();
                float l = 0.0f, r = 0.0f;
                previewAnalog.processSample(hw, l, r);
                buf.setSample(0, i, l);
                buf.setSample(1, i, r);
            }
            renderedHw = true;
        }
    }
    if (!renderedHw) {
        static constexpr float kFreqs[3] = { 261.63f, 329.63f, 392.00f };
        for (int i = 0; i < kTotal; ++i) {
            const float t = float(i) / float(kRate);
            const float env = std::exp(-t * 1.4f) * (1.0f - std::exp(-t * 100.0f));
            float s = 0.0f;
            for (float f : kFreqs) s += 0.16f * std::sin(6.283185f * f * t);
            buf.setSample(0, i, s * env);
            buf.setSample(1, i, s * env);
        }
    }
    dst.deleteFile();
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = dst.createOutputStream()) {
        auto opts = juce::AudioFormatWriterOptions().withSampleRate(kRate).withNumChannels(2).withBitsPerSample(24);
        if (auto writer = wav.createWriterFor(os, opts)) {
            writer->writeFromAudioSampleBuffer(buf, 0, kTotal);
            return dst;
        }
    }
    return {};
}

juce::AudioProcessorEditor* OpenAmSx240Processor::createEditor() {
    return new OpenAmSx240Editor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new OpenAmSx240Processor();
}
