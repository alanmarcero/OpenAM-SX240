#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

// Mapping from APVTS parameter ID -> Tauntek MIDI CC # (from sx240ccmap.pdf)
struct CcParamDef {
    const char* id;
    const char* name;
    uint8_t cc;
    int maxVal;
    int defVal;
};

constexpr CcParamDef kCcParams[] = {
    { "vcf_cutoff",   "VCF Cutoff",     74, 99, 55 },
    { "vcf_res",      "VCF Resonance",  71, 99, 10 },
    { "vcf_eg_amt",   "VCF EG Amt",     24, 99, 40 },
    { "vcf_kcv",      "VCF KCV",        25, 99, 25 },
    { "vcf_lfo",      "VCF LFO Amt",    26, 99, 0  },
    { "vcf_atk",      "VCF Attack",     28, 99, 10 },
    { "vcf_dec",      "VCF Decay",      29, 99, 45 },
    { "vcf_sus",      "VCF Sustain",    30, 99, 50 },
    { "vcf_rel",      "VCF Release",    31, 99, 45 },
    { "vca_amt",      "VCA EG Amt",     32, 99, 50 },
    { "vca_atk",      "VCA Attack",     73, 99, 5  },
    { "vca_dec",      "VCA Decay",      33, 99, 75 },
    { "vca_sus",      "VCA Sustain",    34, 99, 80 },
    { "vca_rel",      "VCA Release",    72, 99, 45 },
    { "vca_lfo",      "VCA LFO Amt",    92, 99, 0  },
    { "dco1_pw",      "DCO1 PW/PWM",    16, 99, 50 },
    { "dco2_coarse",  "DCO2 Coarse",    18, 99, 49 },
    { "dco2_fine",    "DCO2 Fine",      19, 99, 52 },
    { "noise",        "Noise Level",    23, 99, 0  },
    { "hpf",          "HPF Cutoff",     42, 99, 0  },
    { "lfo_speed",    "LFO Speed",      35, 99, 60 },
    { "lfo_delay",    "LFO Delay",      36, 99, 0  },
    { "dco_lfo",      "DCO LFO Amt",    77, 99, 0  },
    { "auto_bend",    "Auto Bend",      41, 99, 0  },
    { "porta_speed",  "Porta Speed",    5,  99, 0  },
    { "ensemble",     "Ensemble On",    43, 1,  1  }
};

constexpr uint32_t kStateMagic = 0x53583234u; // 'SX24'
constexpr uint32_t kStateVersionV1 = 1u;
constexpr uint32_t kStateVersion = 2u;

} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout OpenAmSx240Processor::createParameterLayout() {
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{ "master_vol", 1 }, "Master Volume",
        juce::NormalisableRange<float>(0.0f, 1.25f, 0.01f), 0.85f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{ "lower_vol", 1 }, "Lower Volume",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f));

    for (const auto& p : kCcParams) {
        layout.add(std::make_unique<juce::AudioParameterInt>(
            juce::ParameterID{ p.id, 1 }, p.name, 0, p.maxVal, p.defVal));
    }
    return layout;
}

OpenAmSx240Processor::OpenAmSx240Processor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts_(*this, nullptr, "SX240Params", createParameterLayout()) {

    apvts_.addParameterListener("master_vol", this);
    apvts_.addParameterListener("lower_vol", this);
    for (const auto& p : kCcParams) {
        apvts_.addParameterListener(p.id, this);
    }

    board_.setMidiOutCallback([this](uint8_t byte) {
        midiOutBytes_.push_back(byte);
    });

    autoDiscoverRomsAndPresets();
    lastSession_.initialize();
}

OpenAmSx240Processor::~OpenAmSx240Processor() {
    lastSession_.shutdown();
    apvts_.removeParameterListener("master_vol", this);
    apvts_.removeParameterListener("lower_vol", this);
    for (const auto& p : kCcParams) {
        apvts_.removeParameterListener(p.id, this);
    }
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
    searchDirs.push_back(juce::File("C:\\Users\\Alan\\Development\\OpenAM-SX240\\roms"));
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

    // Load factory presets & sequences first so NVRAM is populated before boot!
    if (auto syx = findFirst({ "factpres.syx", "patches1.syx" }); syx.existsAsFile()) {
        board_.loadSysexFileToNvram(syx.getFullPathName().toStdString());
    }
    if (auto seqSyx = findFirst({ "factseq.syx" }); seqSyx.existsAsFile()) {
        board_.loadSysexFileToNvram(seqSyx.getFullPathName().toStdString());
    }

    auto mstFile = findFirst({ "sx240mst.bin", "SX240MST.BIN" });
    auto slvFile = findFirst({ "sx240slv.bin", "SX240SLV.BIN" });
    auto stockFile = findFirst({ "sx240mst_stock.bin", "Kawai SX-240 ROM Firmware Binary.bin" });

    if (mstFile.existsAsFile()) {
        sx240::Sx240Board::readEpromFile(mstFile.getFullPathName().toStdString(), 16384, tauntekMasterRom_);
    }
    if (stockFile.existsAsFile()) {
        sx240::Sx240Board::readEpromFile(stockFile.getFullPathName().toStdString(), 16384, stockMasterRom_);
    }
    if (slvFile.existsAsFile()) {
        sx240::Sx240Board::readEpromFile(slvFile.getFullPathName().toStdString(), 8192, slaveRom_);
    }

    // Boot preferred firmware
    if (!tauntekMasterRom_.empty() && !slaveRom_.empty()) {
        activeFirmware_ = FirmwareVariant::Tauntek;
        board_.loadRoms(tauntekMasterRom_.data(), tauntekMasterRom_.size(),
                        slaveRom_.data(), slaveRom_.size());
        statusText_ = "2x8031 TAUNTEK OK";
    } else if (!stockMasterRom_.empty() && !slaveRom_.empty()) {
        activeFirmware_ = FirmwareVariant::Stock;
        board_.loadRoms(stockMasterRom_.data(), stockMasterRom_.size(),
                        slaveRom_.data(), slaveRom_.size());
        statusText_ = "2x8031 STOCK 1984";
    } else {
        statusText_ = "LOAD sx240mst.bin + sx240slv.bin";
    }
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
        if (isStockMaster) stockMasterRom_ = m;
        else tauntekMasterRom_ = m;
    }
    if (!s.empty()) slaveRom_ = s;

    const auto& useM = (isStockMaster && !stockMasterRom_.empty()) ? stockMasterRom_
                     : (!tauntekMasterRom_.empty() ? tauntekMasterRom_ : stockMasterRom_);
    if (!useM.empty() && !slaveRom_.empty()) {
        activeFirmware_ = (isStockMaster || tauntekMasterRom_.empty())
                        ? FirmwareVariant::Stock : FirmwareVariant::Tauntek;
        board_.loadRoms(useM.data(), useM.size(), slaveRom_.data(), slaveRom_.size());
        analog_.reset();
        statusText_ = (activeFirmware_ == FirmwareVariant::Tauntek)
                    ? "2x8031 TAUNTEK OK" : "2x8031 STOCK 1984";
        return true;
    }
    return false;
}

bool OpenAmSx240Processor::loadSysexFile(const juce::File& syxFile) {
    if (!syxFile.existsAsFile()) return false;
    std::lock_guard<std::mutex> lock(boardMutex_);
    bool ok = board_.loadSysexFileToNvram(syxFile.getFullPathName().toStdString());
    if (ok && board_.isReady()) {
        // Warm-reset so Master reloads the active patch into Slave immediately
        board_.reset(false);
        statusText_ = "LOADED SYSEX: " + syxFile.getFileName().toStdString();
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

void OpenAmSx240Processor::parameterChanged(const juce::String& parameterID, float newValue) {
    if (restoringState_.load(std::memory_order_acquire))
        return;
    if (parameterID == "master_vol") {
        std::lock_guard<std::mutex> lock(boardMutex_);
        analog_.setMasterVolume(newValue);
        return;
    }
    if (parameterID == "lower_vol") {
        std::lock_guard<std::mutex> lock(boardMutex_);
        analog_.setLowerVolume(newValue);
        return;
    }
    for (const auto& p : kCcParams) {
        if (parameterID == p.id) {
            uint8_t val = (p.maxVal == 1) ? (newValue >= 0.5f ? 99 : 0)
                                          : uint8_t(std::clamp(int(std::lround(newValue)), 0, 99));
            std::lock_guard<std::mutex> lock(boardMutex_);
            enqueuePacedCc(p.cc, val, 0);
            break;
        }
    }
}

void OpenAmSx240Processor::applyModWheelLocked(float val) {
    modWheel_ = std::clamp(val, 0.0f, 1.0f);
    const bool engage = modWheel_ > 0.10f;
    if (engage != modWheelEngagedLfo_) {
        modWheelEngagedLfo_ = engage;
        board_.setPanelButton(2, 7, engage);
    }
}

void OpenAmSx240Processor::enqueuePacedCc(uint8_t cc, uint8_t value, uint8_t channel) {
    uint8_t status = uint8_t(0xB0 | (channel & 0x0F));
    // Coalesce duplicate CC already waiting in queue so sweeps stay super snappy!
    for (auto& q : ccQueue_) {
        if (q.status == status && q.cc == cc) {
            q.val = value;
            return;
        }
    }
    ccQueue_.push_back({ status, cc, value });
}

void OpenAmSx240Processor::pumpDeferredActions(int stepUs) {
    // 1. Paced MIDI CC delivery (~4.5 ms spacing so Tauntek's 1-slot CC mailbox never drops a CC)
    if (ccCooldownUs_ > 0) {
        ccCooldownUs_ = std::max(0, ccCooldownUs_ - stepUs);
    }
    if (ccCooldownUs_ == 0 && !ccQueue_.empty()) {
        auto q = ccQueue_.front();
        ccQueue_.pop_front();
        uint8_t msg[3] = { q.status, q.cc, q.val };
        board_.sendMidiMessage(msg, 3);
        ccCooldownUs_ = 4500;
    }

    // 2. Automated button sequence (e.g., 1-click Parameter Matrix cell jump or Program recall)
    if (seqWaitUs_ > 0) {
        seqWaitUs_ -= stepUs;
        if (seqWaitUs_ <= 0) {
            if (seqHolding_) {
                board_.setPanelButton(seqCurRow_, seqCurBit_, false);
                seqHolding_ = false;
                if (!buttonSeq_.empty()) {
                    seqWaitUs_ = buttonSeq_.front().gapUs;
                    buttonSeq_.pop_front();
                }
            }
        }
    }
    if (seqWaitUs_ <= 0 && !seqHolding_ && !buttonSeq_.empty()) {
        const auto& s = buttonSeq_.front();
        seqCurRow_ = s.row;
        seqCurBit_ = s.bit;
        board_.setPanelButton(seqCurRow_, seqCurBit_, true);
        seqHolding_ = true;
        seqWaitUs_ = s.holdUs;
    }
}

void OpenAmSx240Processor::prepareToPlay(double sampleRate, int /*samplesPerBlock*/) {
    std::lock_guard<std::mutex> lock(boardMutex_);
    sampleRate_ = std::max(8000.0, sampleRate);
    analog_.setSampleRate(sampleRate_);
    usAccum_ = 0.0;
    lastPpq_ = -1.0;
}

void OpenAmSx240Processor::releaseResources() {}

bool OpenAmSx240Processor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void OpenAmSx240Processor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) {
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();

    const int numSamples = buffer.getNumSamples();
    float* outL = buffer.getWritePointer(0);
    float* outR = buffer.getWritePointer(1);

    std::lock_guard<std::mutex> lock(boardMutex_);
    if (!board_.isReady()) {
        midiMessages.clear();
        return;
    }

    // Optional Host BPM Sync -> SX-240 CLKI (24 PPQN -> 1 pulse per 1/24 quarter note, or 16th note = 4/quarter)
    if (hostClockSync_) {
        if (auto* ph = getPlayHead()) {
            if (auto pos = ph->getPosition()) {
                if (pos->getIsPlaying()) {
                    if (auto ppq = pos->getPpqPosition()) {
                        // Pulse CLKI 4 times per quarter note (16th notes — matches Tauntek Step Seq & Ex Tempo!)
                        double step = std::floor(*ppq * 4.0);
                        if (lastPpq_ >= 0.0 && step > std::floor(lastPpq_ * 4.0)) {
                            board_.pulseExtClock();
                        }
                        lastPpq_ = *ppq;
                    }
                } else {
                    lastPpq_ = -1.0;
                }
            }
        }
    }

    auto midiIt = midiMessages.begin();
    const double usPerSample = 1000000.0 / sampleRate_;
    sx240::VoiceBoardState hw = board_.getVoiceBoardState();
    int hwRefreshDecim = 0;

    for (int i = 0; i < numSamples; ++i) {
        // Deliver sample-accurate incoming MIDI events into Master 8031 RXD!
        while (midiIt != midiMessages.end() && (*midiIt).samplePosition <= i) {
            const auto msg = (*midiIt).getMessage();
            const uint8_t* raw = msg.getRawData();
            const int sz = msg.getRawDataSize();
            if (sz > 0) {
                if (msg.isNoteOn()) {
                    int k = msg.getNoteNumber() - 36;
                    if (k >= 0 && k < 61) midiKeys_[k] = true;
                    board_.sendMidiMessage(raw, size_t(sz));
                } else if (msg.isNoteOff()) {
                    int k = msg.getNoteNumber() - 36;
                    if (k >= 0 && k < 61) midiKeys_[k] = false;
                    board_.sendMidiMessage(raw, size_t(sz));
                } else if (msg.isController() && sz >= 3) {
                    if (raw[1] == 1)
                        applyModWheelLocked(float(raw[2]) / 127.0f);
                    enqueuePacedCc(raw[1], raw[2], uint8_t(raw[0] & 0x0F));
                    lastSession_.markDirty();
                } else if (msg.isProgramChange() && sz >= 2) {
                    currentProgram_.store(std::clamp(int(raw[1]), 0, 47));
                    board_.sendMidiMessage(raw, size_t(sz));
                    lastSession_.markDirty();
                } else {
                    board_.sendMidiMessage(raw, size_t(sz));
                    if (msg.isSysEx())
                        lastSession_.markDirty();
                }
            }
            ++midiIt;
        }

        // Advance dual-8031 CPUs in lockstep with audio clock
        usAccum_ += usPerSample;
        int stepUs = int(usAccum_);
        if (stepUs > 0) {
            pumpDeferredActions(stepUs);
            board_.stepMicroseconds(stepUs);
            usAccum_ -= double(stepUs);
        }

        // Snapshot voice board hardware state every 4 samples (~83 us)
        if ((hwRefreshDecim++ & 3) == 0) {
            hw = board_.getVoiceBoardState();
        }

        float l = 0.0f, r = 0.0f;
        analog_.processSample(hw, l, r);
        outL[i] = l;
        outR[i] = r;

        if ((++scopeDecim_ & 7) == 0) {
            scopeL_[scopePos_] = l;
            scopeR_[scopePos_] = r;
            scopePos_ = (scopePos_ + 1) & 127;
        }
    }

    // Forward any MIDI / SysEx bytes emitted by Slave 8031 TXD out to DAW
    midiMessages.clear();
    if (!midiOutBytes_.empty()) {
        // Package complete SysEx blocks or raw bytes cleanly
        size_t pos = 0;
        while (pos < midiOutBytes_.size()) {
            if (midiOutBytes_[pos] == 0xF0) {
                size_t end = pos + 1;
                while (end < midiOutBytes_.size() && midiOutBytes_[end] != 0xF7) ++end;
                if (end < midiOutBytes_.size()) {
                    midiMessages.addEvent(juce::MidiMessage::createSysExMessage(
                        midiOutBytes_.data() + pos + 1, int(end - pos - 1)), 0);
                    pos = end + 1;
                    continue;
                } else {
                    // Wait for closing F7 on a future block
                    break;
                }
            }
            ++pos;
        }
        if (pos > 0) {
            midiOutBytes_.erase(midiOutBytes_.begin(), midiOutBytes_.begin() + ptrdiff_t(pos));
        }
    }
}

void OpenAmSx240Processor::setCurrentProgram(int index) {
    uiSelectProgram(std::clamp(index, 0, 47));
}

const juce::String OpenAmSx240Processor::getProgramName(int index) {
    std::lock_guard<std::mutex> lock(boardMutex_);
    int p = std::clamp(index, 0, 47);
    char bank = char('A' + (p / 8));
    int num = (p % 8) + 1;
    return juce::String::formatted("%c-%d %s", bank, num, board_.readNvramPatchName(p).c_str());
}

void OpenAmSx240Processor::getStateInformation(juce::MemoryBlock& destData) {
    auto apvtsState = apvts_.copyState();
    juce::String apvtsXmlStr;
    if (auto xml = apvtsState.createXml())
        apvtsXmlStr = xml->toString();

    std::lock_guard<std::mutex> lock(boardMutex_);
    // Settle any in-flight UI button sequence or CC mailbox before snapshotting hardware state
    if (board_.isReady() && (!buttonSeq_.empty() || seqHolding_ || !ccQueue_.empty())) {
        int remainUs = 250000;
        while (remainUs > 0 && (!buttonSeq_.empty() || seqHolding_ || !ccQueue_.empty())) {
            int s = std::min(remainUs, 1000);
            pumpDeferredActions(s);
            board_.stepMicroseconds(s);
            remainUs -= s;
        }
        // Run an extra 20 ms so Master->Slave finishes latching DACs & VFD
        for (int i = 0; i < 20; ++i)
            board_.stepMicroseconds(1000);
    }

    juce::MemoryOutputStream out(destData, false);
    out.writeInt(int(kStateMagic));
    out.writeInt(int(kStateVersion));
    out.writeInt(int(activeFirmware_));
    out.writeFloat(analog_.masterVolume());
    out.writeBool(board_.isMemoryProtectReleased());
    out.writeBool(hostClockSync_);
    const auto& nv = board_.nvram();
    out.write(nv.data(), nv.size());

    // V2 extensions: active program index, APVTS parameters, and full dual-8031 live machine snapshot
    out.writeInt(currentProgram_.load());
    out.writeString(apvtsXmlStr);
    const bool hasSnap = board_.isReady();
    out.writeBool(hasSnap);
    if (hasSnap) {
        const auto snap = board_.saveSnapshot();
        out.writeInt(int(sizeof(snap)));
        out.write(&snap, sizeof(snap));
    }
}

void OpenAmSx240Processor::setStateInformation(const void* data, int sizeInBytes) {
    if (lastSession_.shouldIgnoreIncomingState())
        return;
    if (!data || sizeInBytes < 20) return;
    juce::MemoryInputStream in(data, size_t(sizeInBytes), false);
    uint32_t magic = uint32_t(in.readInt());
    uint32_t ver = uint32_t(in.readInt());
    if (magic != kStateMagic || (ver != kStateVersionV1 && ver != kStateVersion)) return;

    int fw = in.readInt();
    float vol = in.readFloat();
    bool memRel = in.readBool();
    bool clkSync = in.readBool();

    std::array<uint8_t, 8192> nv{};
    if (in.read(nv.data(), int(nv.size())) != int(nv.size()))
        return;

    int restoredProgram = 0;
    juce::String apvtsXmlStr;
    bool hasSnap = false;
    sx240::Sx240Board::MachineSnapshot snap{};
    if (ver >= kStateVersion && !in.isExhausted()) {
        restoredProgram = std::clamp(in.readInt(), 0, 47);
        apvtsXmlStr = in.readString();
        hasSnap = in.readBool();
        if (hasSnap) {
            const int snapSize = in.readInt();
            if (snapSize == int(sizeof(snap)) && in.read(&snap, sizeof(snap)) == int(sizeof(snap))) {
                hasSnap = true;
            } else {
                hasSnap = false;
            }
        }
    }

    {
        auto suppressDirty = lastSession_.suppressMarkingDirty();
        restoringState_.store(true, std::memory_order_release);
        if (apvtsXmlStr.isNotEmpty()) {
            if (auto xml = juce::XmlDocument::parse(apvtsXmlStr)) {
                if (xml->hasTagName(apvts_.state.getType()))
                    apvts_.replaceState(juce::ValueTree::fromXml(*xml));
            }
        }
        restoringState_.store(false, std::memory_order_release);

        std::lock_guard<std::mutex> lock(boardMutex_);
        ccQueue_.clear();
        ccCooldownUs_ = 0;
        buttonSeq_.clear();
        seqWaitUs_ = 0;
        seqHolding_ = false;
        uiKeys_.fill(false);
        midiKeys_.fill(false);

        currentProgram_.store(restoredProgram);
        board_.setNvram(nv.data(), nv.size());
        board_.setMemoryProtectRelease(memRel);
        analog_.reset();
        analog_.setMasterVolume(vol);
        if (auto* lv = apvts_.getRawParameterValue("lower_vol"))
            analog_.setLowerVolume(lv->load());
        hostClockSync_ = clkSync;

        FirmwareVariant targetFw = (fw == 1 && !stockMasterRom_.empty())
                                 ? FirmwareVariant::Stock : FirmwareVariant::Tauntek;
        const auto& mRom = (targetFw == FirmwareVariant::Stock && !stockMasterRom_.empty())
                         ? stockMasterRom_ : tauntekMasterRom_;
        if (!mRom.empty() && !slaveRom_.empty()) {
            if (!board_.isReady() || activeFirmware_ != targetFw || !hasSnap) {
                activeFirmware_ = targetFw;
                board_.loadRoms(mRom.data(), mRom.size(), slaveRom_.data(), slaveRom_.size());
            }
            if (hasSnap && board_.isReady()) {
                board_.loadSnapshot(snap);
            }
        }
    }

    lastSession_.onExternalStateRestored();
}

void OpenAmSx240Processor::uiSetPanelButton(int row, int bit, bool pressed) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        board_.setPanelButton(row, bit, pressed);
    }
    if (!pressed) {
        updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
        lastSession_.markDirty();
    }
}

void OpenAmSx240Processor::uiPressPanelButton(int row, int bit, int holdMs) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        board_.pressPanelButtonBriefly(row, bit, holdMs);
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiQueueWheel(int steps) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        board_.queueWheelDelta(steps);
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSetPitchBendLever(float val) {
    std::lock_guard<std::mutex> lock(boardMutex_);
    board_.setPitchBendLever(val);
}

void OpenAmSx240Processor::uiSetModWheel(float val) {
    const float clamped = std::clamp(val, 0.0f, 1.0f);
    std::lock_guard<std::mutex> lock(boardMutex_);
    applyModWheelLocked(clamped);
    enqueuePacedCc(1, uint8_t(std::lround(clamped * 127.0f)), 0);
}

void OpenAmSx240Processor::uiSetKey(int key0to60, bool down) {
    if (key0to60 < 0 || key0to60 >= 61) return;
    std::lock_guard<std::mutex> lock(boardMutex_);
    uiKeys_[key0to60] = down;
    board_.setKeyState(key0to60, down);
}

void OpenAmSx240Processor::uiSetMemoryProtectRelease(bool writeEnabled) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        board_.setMemoryProtectRelease(writeEnabled);
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSetHostClockSync(bool enabled) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        hostClockSync_ = enabled;
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSetMasterVolume(float vol) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        analog_.setMasterVolume(vol);
    }
    if (auto* p = apvts_.getParameter("master_vol"))
        p->setValueNotifyingHost(p->convertTo0to1(std::clamp(vol, 0.0f, 1.25f)));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSetLowerVolume(float vol) {
    const float clamped = std::clamp(vol, 0.0f, 1.0f);
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        analog_.setLowerVolume(clamped);
    }
    if (auto* p = apvts_.getParameter("lower_vol"))
        p->setValueNotifyingHost(p->convertTo0to1(clamped));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSelectProgram(int prog0to47) {
    prog0to47 = std::clamp(prog0to47, 0, 47);
    currentProgram_.store(prog0to47);
    int bank = prog0to47 / 8; // 0..5 -> Bank A..F -> row 3, bits 7..2
    int num = prog0to47 % 8;  // 0..7 -> Num 1..8  -> row 4, bits 7..0
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        buttonSeq_.clear();
        buttonSeq_.push_back({ 3, 7 - bank, 32000, 28000 });
        buttonSeq_.push_back({ 4, 7 - num,  32000, 20000 });
    }
    updateHostDisplay(ChangeDetails().withProgramChanged(true).withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiSelectParamMatrixCell(int targetIdx0to41) {
    if (targetIdx0to41 < 0 || targetIdx0to41 >= 42) return;
    std::lock_guard<std::mutex> lock(boardMutex_);
    int cur = board_.activeParamMatrixIndex();
    if (cur == targetIdx0to41) return;

    buttonSeq_.clear();
    if (cur < 0) {
        // First press RIGHT once to enter parameter edit mode, then step from current internal index 0x10
        cur = int(board_.masterCpu().iram(0x10));
        if (cur < 0 || cur >= 42) cur = 0;
    }

    int curRow = cur / 21;
    int curCol = cur % 21;
    int dstRow = targetIdx0to41 / 21;
    int dstCol = targetIdx0to41 % 21;

    // Step across row first via UP/DOWN (row 0, bit 5) if needed
    if (curRow != dstRow) {
        // Note: Master 0x1226 adjusts col slightly when crossing cols 11..15 between rows,
        // so simulate exact row jump from Master 0x122B..0x1248!
        if (curRow == 0) {
            if (cur >= 11 && cur < 16) cur += 1;
            cur += 21;
        } else {
            if (cur >= 33 && cur < 37) cur -= 1;
            cur -= 21;
        }
        curCol = cur % 21;
        buttonSeq_.push_back({ 0, 5, 22000, 18000 });
    }

    // Shortest wrap-around distance along the 21-column row (RIGHT = row 0 bit 4, LEFT = row 0 bit 6)
    int rightSteps = (dstCol - curCol + 21) % 21;
    int leftSteps = (curCol - dstCol + 21) % 21;
    if (rightSteps == 0 && board_.activeParamMatrixIndex() < 0) {
        // Pulse RIGHT then LEFT so Master displays the parameter name on VFD
        buttonSeq_.push_back({ 0, 4, 22000, 18000 });
        buttonSeq_.push_back({ 0, 6, 22000, 18000 });
    } else if (rightSteps <= leftSteps) {
        for (int i = 0; i < rightSteps; ++i)
            buttonSeq_.push_back({ 0, 4, 22000, 18000 });
    } else {
        for (int i = 0; i < leftSteps; ++i)
            buttonSeq_.push_back({ 0, 6, 22000, 18000 });
    }
}

void OpenAmSx240Processor::uiSwitchFirmware(FirmwareVariant variant) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        const auto& mRom = (variant == FirmwareVariant::Stock) ? stockMasterRom_ : tauntekMasterRom_;
        if (mRom.empty() || slaveRom_.empty()) return;
        activeFirmware_ = variant;
        board_.loadRoms(mRom.data(), mRom.size(), slaveRom_.data(), slaveRom_.size());
        analog_.reset();
        statusText_ = (activeFirmware_ == FirmwareVariant::Tauntek)
                    ? "TAUNTEK OS + SLAVE READY" : "STOCK 1984 OS READY";
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

void OpenAmSx240Processor::uiReboot(bool coldReset) {
    {
        std::lock_guard<std::mutex> lock(boardMutex_);
        if (!board_.isReady()) return;
        board_.reset(coldReset);
        analog_.reset();
    }
    updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
    lastSession_.markDirty();
}

OpenAmSx240Processor::UiSnapshot OpenAmSx240Processor::getUiSnapshot() const {
    std::lock_guard<std::mutex> lock(boardMutex_);
    UiSnapshot snap;
    snap.panel = board_.panelState();
    snap.vfdAscii = board_.isReady() ? board_.decodeVfdAscii() : "NO ROM  ";
    snap.activeParamIdx = board_.activeParamMatrixIndex();
    snap.activeVoices = analog_.activeVoiceMask();
    for (int v = 0; v < 8; ++v) snap.voiceEnvs[v] = analog_.voiceEnvLevel(v);
    for (int i = 0; i < 128; ++i) {
        int idx = (scopePos_ + i) & 127;
        snap.scopeL[i] = scopeL_[idx];
        snap.scopeR[i] = scopeR_[idx];
    }
    snap.romsLoaded = board_.isReady();
    snap.hasStockRom = !stockMasterRom_.empty();
    snap.memProtectRelease = board_.isMemoryProtectReleased();
    snap.hostClockSync = hostClockSync_;
    snap.firmware = activeFirmware_;
    snap.pitchBendLever = board_.pitchBendLever();
    snap.modWheel = modWheel_;
    snap.masterVolume = analog_.masterVolume();
    snap.lowerVolume = analog_.lowerVolume();
    for (int k = 0; k < 61; ++k) snap.keysDown[k] = uiKeys_[k] || midiKeys_[k];
    snap.statusText = statusText_;
    return snap;
}

std::vector<std::string> OpenAmSx240Processor::getAllPatchNames() const {
    std::lock_guard<std::mutex> lock(boardMutex_);
    std::vector<std::string> names;
    names.reserve(48);
    for (int p = 0; p < 48; ++p) {
        names.push_back(board_.readNvramPatchName(p));
    }
    return names;
}

void OpenAmSx240Processor::runIdleUiCycles(int milliseconds) {
    std::lock_guard<std::mutex> lock(boardMutex_);
    if (!board_.isReady()) return;
    int remain = milliseconds * 1000;
    while (remain > 0) {
        int s = std::min(remain, 1000);
        pumpDeferredActions(s);
        board_.stepMicroseconds(s);
        remain -= s;
    }
}

juce::AudioProcessorEditor* OpenAmSx240Processor::createEditor() {
    return new OpenAmSx240Editor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new OpenAmSx240Processor();
}
