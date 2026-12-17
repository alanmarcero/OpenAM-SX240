/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "PostFxRack.h"
#include "SafetyLimiter.h"
#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef NOGDI
  #define NOGDI
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#else
 #include <dlfcn.h>
#endif

namespace suite
{

// Pure C++17 CRC32 (ISO 3309 / IEEE 802.3) for ROM & patch checksums.
inline uint32_t crc32(const uint8_t *data, size_t len) noexcept
{
    uint32_t crc = 0xFFFFFFFFu;
    if (data == nullptr)
        return 0u;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xEDB88320u & static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u)));
    }
    return ~crc;
}

// Pure C++17 FNV-1a 64-bit fast hash for patch deduplication.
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

// Pure C++17 SHA-256 returning lowercase 64-char hex string (used for hardware ROM verification).
inline std::string sha256Hex(const uint8_t *data, size_t len)
{
    static constexpr uint32_t kK[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    auto rotr = [](uint32_t x, uint32_t n) noexcept -> uint32_t { return (x >> n) | (x << (32u - n)); };

    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    const uint64_t totalBits = static_cast<uint64_t>(len) * 8ULL;
    const size_t rem = len % 64;
    const size_t padLen = (rem < 56) ? (56 - rem) : (120 - rem);
    const size_t totalBytes = len + padLen + 8;

    auto getByte = [&](size_t idx) noexcept -> uint8_t {
        if (idx < len)
            return (data != nullptr) ? data[idx] : 0u;
        if (idx == len)
            return 0x80u;
        if (idx >= totalBytes - 8) {
            const int shift = static_cast<int>((totalBytes - 1 - idx) * 8);
            return static_cast<uint8_t>((totalBits >> shift) & 0xFFu);
        }
        return 0u;
    };

    uint32_t w[64]{};
    for (size_t off = 0; off < totalBytes; off += 64) {
        for (int i = 0; i < 16; ++i) {
            const size_t p = off + static_cast<size_t>(i) * 4;
            w[i] = (static_cast<uint32_t>(getByte(p)) << 24)
                 | (static_cast<uint32_t>(getByte(p + 1)) << 16)
                 | (static_cast<uint32_t>(getByte(p + 2)) << 8)
                 | static_cast<uint32_t>(getByte(p + 3));
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = k + S1 + ch + kK[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            k = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += k;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(64, '0');
    for (int i = 0; i < 8; ++i) {
        for (int n = 0; n < 8; ++n)
            out[static_cast<size_t>(i * 8 + n)] = kHex[(h[i] >> ((7 - n) * 4)) & 0xFu];
    }
    return out;
}

enum class ScaleLockType : int
{
    Off = 0,
    Major,
    Minor,
    Dorian,
    Phrygian,
    Lydian,
    Mixolydian,
    Pentatonic,
    MinorPentatonic,
    HarmonicMinor,
    WholeTone,
    Blues
};

inline int applyScaleLock(int midiNote, int rootPc, ScaleLockType type) noexcept
{
    if (type == ScaleLockType::Off)
        return std::clamp(midiNote, 0, 127);

    // 12-bit pitch-class masks relative to root (bit 0 = root)
    static constexpr uint16_t kMasks[] = {
        0x0FFFu, // Off
        0x0AB5u, // Major: 0,2,4,5,7,9,11
        0x05ADu, // Minor: 0,2,3,5,7,8,10
        0x06ADu, // Dorian: 0,2,3,5,7,9,10
        0x05ABu, // Phrygian: 0,1,3,5,7,8,10
        0x0AD5u, // Lydian: 0,2,4,6,7,9,11
        0x06B5u, // Mixolydian: 0,2,4,5,7,9,10
        0x0295u, // Pentatonic: 0,2,4,7,9
        0x04A9u, // Minor Pent: 0,3,5,7,10
        0x09ADu, // Harmonic Minor: 0,2,3,5,7,8,11
        0x0555u, // Whole Tone: 0,2,4,6,8,10
        0x04E9u  // Blues: 0,3,5,6,7,10
    };
    const int idx = std::clamp(static_cast<int>(type), 0, 11);
    const uint16_t mask = kMasks[idx];
    const int root = ((rootPc % 12) + 12) % 12;
    const int note = std::clamp(midiNote, 0, 127);
    const int rel = ((note - root) % 12 + 12) % 12;
    if ((mask & (1u << rel)) != 0)
        return note;

    for (int d = 1; d <= 6; ++d) {
        if (note - d >= 0) {
            const int rLo = ((note - d - root) % 12 + 12) % 12;
            if ((mask & (1u << rLo)) != 0)
                return note - d;
        }
        if (note + d <= 127) {
            const int rHi = ((note + d - root) % 12 + 12) % 12;
            if ((mask & (1u << rHi)) != 0)
                return note + d;
        }
    }
    return note;
}

// Dynamic runtime ODDSound MTS-ESP client loader (zero compile/link dependency; graceful fallback when absent).
class MtsEspClient final
{
public:
    MtsEspClient() { tryConnect(); }
    ~MtsEspClient() { disconnect(); }

    MtsEspClient(const MtsEspClient &) = delete;
    MtsEspClient &operator=(const MtsEspClient &) = delete;

    bool tryConnect() noexcept
    {
        if (client_ != nullptr)
            return true;
#if defined(_WIN32)
        const char *paths[] = {"LIBMTS.dll", "C:\\Program Files\\Common Files\\MTS-ESP\\LIBMTS.dll"};
        for (const char *p : paths) {
            lib_ = static_cast<void *>(LoadLibraryA(p));
            if (lib_ != nullptr)
                break;
        }
        if (lib_ == nullptr)
            return false;
        auto sym = [this](const char *name) noexcept -> void * {
            return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(lib_), name));
        };
#elif defined(__APPLE__)
        const char *paths[] = {
            "/Library/Application Support/MTS-ESP/libMTS.dylib",
            "libMTS.dylib"
        };
        for (const char *p : paths) {
            lib_ = dlopen(p, RTLD_NOW | RTLD_LOCAL);
            if (lib_ != nullptr)
                break;
        }
        if (lib_ == nullptr)
            return false;
        auto sym = [this](const char *name) noexcept -> void * { return dlsym(lib_, name); };
#else
        const char *paths[] = {"/usr/local/lib/libMTS.so", "/usr/lib/libMTS.so", "libMTS.so"};
        for (const char *p : paths) {
            lib_ = dlopen(p, RTLD_NOW | RTLD_LOCAL);
            if (lib_ != nullptr)
                break;
        }
        if (lib_ == nullptr)
            return false;
        auto sym = [this](const char *name) noexcept -> void * { return dlsym(lib_, name); };
#endif
        registerFn_ = reinterpret_cast<RegisterFn>(sym("MTS_RegisterClient"));
        deregisterFn_ = reinterpret_cast<DeregisterFn>(sym("MTS_DeregisterClient"));
        hasMasterFn_ = reinterpret_cast<HasMasterFn>(sym("MTS_HasMaster"));
        noteToFreqFn_ = reinterpret_cast<NoteToFreqFn>(sym("MTS_NoteToFrequency"));
        scaleNameFn_ = reinterpret_cast<ScaleNameFn>(sym("MTS_GetScaleName"));
        if (registerFn_ == nullptr || deregisterFn_ == nullptr || hasMasterFn_ == nullptr || noteToFreqFn_ == nullptr) {
            disconnect();
            return false;
        }
        client_ = registerFn_();
        return client_ != nullptr;
    }

    void disconnect() noexcept
    {
        if (client_ != nullptr && deregisterFn_ != nullptr)
            deregisterFn_(client_);
        client_ = nullptr;
        if (lib_ != nullptr) {
#if defined(_WIN32)
            FreeLibrary(static_cast<HMODULE>(lib_));
#else
            dlclose(lib_);
#endif
            lib_ = nullptr;
        }
        registerFn_ = nullptr;
        deregisterFn_ = nullptr;
        hasMasterFn_ = nullptr;
        noteToFreqFn_ = nullptr;
        scaleNameFn_ = nullptr;
    }

    bool isLibraryLoaded() const noexcept { return client_ != nullptr; }

    bool hasMaster() const noexcept
    {
        return client_ != nullptr && hasMasterFn_ != nullptr && hasMasterFn_(client_);
    }

    double noteToHz(int midiNote, int midiChannel = -1) const noexcept
    {
        if (!hasMaster())
            return 0.0;
        const char n = static_cast<char>(std::clamp(midiNote, 0, 127));
        const char ch = (midiChannel >= 0 && midiChannel < 16) ? static_cast<char>(midiChannel) : static_cast<char>(-1);
        return noteToFreqFn_(client_, n, ch);
    }

    std::string scaleName() const
    {
        if (!hasMaster() || scaleNameFn_ == nullptr)
            return {};
        const char *name = scaleNameFn_(client_);
        return (name != nullptr) ? std::string(name) : std::string();
    }

private:
    using RegisterFn = void *(*)();
    using DeregisterFn = void (*)(void *);
    using HasMasterFn = bool (*)(void *);
    using NoteToFreqFn = double (*)(void *, char, char);
    using ScaleNameFn = const char *(*)(void *);

    void *lib_ = nullptr;
    void *client_ = nullptr;
    RegisterFn registerFn_ = nullptr;
    DeregisterFn deregisterFn_ = nullptr;
    HasMasterFn hasMasterFn_ = nullptr;
    NoteToFreqFn noteToFreqFn_ = nullptr;
    ScaleNameFn scaleNameFn_ = nullptr;
};

// Pure C++17 Scala (.scl + .kbm) & AnaMark (.tun) microtuning table.
// Zero allocations during noteToHz() / noteToMidiFloat().
class TuningTable final
{
public:
    TuningTable() { resetTo12Tet(440.0, 0.0); }

    void resetTo12Tet(double a4Hz = 440.0, double fineCents = 0.0) noexcept
    {
        a4Hz_ = std::clamp(a4Hz, 415.0, 466.0);
        fineCents_ = std::clamp(fineCents, -100.0, 100.0);
        customLoaded_ = false;
        scaleName_ = "12-TET";
        const double refA4 = a4Hz_ * std::pow(2.0, fineCents_ / 1200.0);
        for (int n = 0; n < 128; ++n)
            hz_[static_cast<size_t>(n)] = refA4 * std::pow(2.0, (static_cast<double>(n) - 69.0) / 12.0);
    }

    bool loadSclText(const std::string &sclText, const std::string &kbmText = {})
    {
        std::istringstream iss(sclText);
        std::string line;
        std::string description;
        int expectedCount = -1;
        std::vector<double> cents;

        while (std::getline(iss, line)) {
            const auto first = line.find_first_not_of(" \t\r\n");
            if (first == std::string::npos)
                continue;
            if (line[first] == '!')
                continue;
            const std::string trimmed = line.substr(first);
            if (description.empty() && expectedCount < 0) {
                description = trimmed;
                continue;
            }
            if (expectedCount < 0) {
                expectedCount = std::atoi(trimmed.c_str());
                if (expectedCount <= 0 || expectedCount > 128)
                    return false;
                cents.reserve(static_cast<size_t>(expectedCount));
                continue;
            }
            // Parse either cents (contains '.') or ratio (a/b or integer)
            const auto tokEnd = trimmed.find_first_of(" \t\r\n");
            const std::string tok = trimmed.substr(0, tokEnd);
            if (tok.find('.') != std::string::npos) {
                cents.push_back(std::atof(tok.c_str()));
            } else {
                const auto slash = tok.find('/');
                if (slash != std::string::npos) {
                    const double num = std::atof(tok.substr(0, slash).c_str());
                    const double den = std::atof(tok.substr(slash + 1).c_str());
                    if (num <= 0.0 || den <= 0.0)
                        return false;
                    cents.push_back(1200.0 * std::log2(num / den));
                } else {
                    const double val = std::atof(tok.c_str());
                    if (val <= 0.0)
                        return false;
                    cents.push_back(1200.0 * std::log2(val));
                }
            }
            if (static_cast<int>(cents.size()) >= expectedCount)
                break;
        }

        if (expectedCount <= 0 || static_cast<int>(cents.size()) < expectedCount)
            return false;

        int refNote = 69;
        double refHz = a4Hz_;
        int middleNote = 60;
        std::vector<int> kbmMap;
        int kbmSize = 0;
        int formalOctave = expectedCount;

        if (!kbmText.empty()) {
            std::istringstream kiss(kbmText);
            std::vector<std::string> klines;
            while (std::getline(kiss, line)) {
                const auto first = line.find_first_not_of(" \t\r\n");
                if (first == std::string::npos || line[first] == '!')
                    continue;
                klines.push_back(line.substr(first));
            }
            if (klines.size() >= 7) {
                kbmSize = std::atoi(klines[0].c_str());
                middleNote = std::clamp(std::atoi(klines[3].c_str()), 0, 127);
                refNote = std::clamp(std::atoi(klines[4].c_str()), 0, 127);
                const double parsedHz = std::atof(klines[5].c_str());
                if (parsedHz >= 20.0 && parsedHz <= 20000.0)
                    refHz = parsedHz;
                formalOctave = std::max(1, std::atoi(klines[6].c_str()));
                for (size_t i = 7; i < klines.size() && static_cast<int>(kbmMap.size()) < kbmSize; ++i) {
                    if (klines[i][0] == 'x' || klines[i][0] == 'X')
                        kbmMap.push_back(-1);
                    else
                        kbmMap.push_back(std::atoi(klines[i].c_str()));
                }
            }
        }

        const double periodCents = cents.back();
        auto degreeCents = [&](int degree) noexcept -> double {
            const int oct = (degree >= 0) ? (degree / formalOctave) : ((degree - formalOctave + 1) / formalOctave);
            const int rem = degree - oct * formalOctave;
            const double stepC = (rem == 0) ? 0.0 : cents[static_cast<size_t>(std::min(rem - 1, expectedCount - 1))];
            return static_cast<double>(oct) * periodCents + stepC;
        };

        auto noteToCents = [&](int n) noexcept -> double {
            if (kbmSize <= 0 || kbmMap.empty())
                return degreeCents(n - middleNote);
            const int diff = n - middleNote;
            const int oct = (diff >= 0) ? (diff / kbmSize) : ((diff - kbmSize + 1) / kbmSize);
            const int idx = diff - oct * kbmSize;
            const int mapped = kbmMap[static_cast<size_t>(std::clamp(idx, 0, static_cast<int>(kbmMap.size()) - 1))];
            if (mapped < 0)
                return degreeCents(n - middleNote);
            return static_cast<double>(oct) * periodCents + degreeCents(mapped);
        };

        const double refCents = noteToCents(refNote);
        const double fineMul = std::pow(2.0, fineCents_ / 1200.0);
        for (int n = 0; n < 128; ++n) {
            const double delta = noteToCents(n) - refCents;
            hz_[static_cast<size_t>(n)] = refHz * fineMul * std::pow(2.0, delta / 1200.0);
        }
        customLoaded_ = true;
        scaleName_ = description.empty() ? "Scala Custom" : description;
        return true;
    }

    bool loadTunText(const std::string &tunText)
    {
        std::istringstream iss(tunText);
        std::string line;
        bool inTuning = false;
        bool foundAny = false;
        std::array<double, 128> parsedCents{};
        for (int n = 0; n < 128; ++n)
            parsedCents[static_cast<size_t>(n)] = static_cast<double>(n) * 100.0;

        while (std::getline(iss, line)) {
            const auto first = line.find_first_not_of(" \t\r\n");
            if (first == std::string::npos || line[first] == ';')
                continue;
            const std::string t = line.substr(first);
            if (t[0] == '[') {
                inTuning = (t.find("Exact Tuning") != std::string::npos || t.find("Tuning]") != std::string::npos);
                continue;
            }
            if (!inTuning)
                continue;
            const auto eq = t.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string lhs = t.substr(0, eq);
            if (lhs.rfind("note ", 0) == 0) {
                const int idx = std::atoi(lhs.c_str() + 5);
                if (idx >= 0 && idx < 128) {
                    parsedCents[static_cast<size_t>(idx)] = std::atof(t.c_str() + eq + 1);
                    foundAny = true;
                }
            }
        }
        if (!foundAny)
            return false;

        const double refA4 = a4Hz_ * std::pow(2.0, fineCents_ / 1200.0);
        const double c0Hz = refA4 * std::pow(2.0, -69.0 / 12.0);
        for (int n = 0; n < 128; ++n)
            hz_[static_cast<size_t>(n)] = c0Hz * std::pow(2.0, parsedCents[static_cast<size_t>(n)] / 1200.0);
        customLoaded_ = true;
        scaleName_ = "TUN Custom";
        return true;
    }

    double noteToHz(int midiNote, const MtsEspClient *mts = nullptr, int midiChannel = -1) const noexcept
    {
        if (mts != nullptr && mts->hasMaster()) {
            const double h = mts->noteToHz(midiNote, midiChannel);
            if (h > 1.0 && std::isfinite(h))
                return h;
        }
        return hz_[static_cast<size_t>(std::clamp(midiNote, 0, 127))];
    }

    // Converts a MIDI note to effective fractional MIDI note number relative to A4=440Hz 12-TET.
    double noteToMidiFloat(int midiNote, const MtsEspClient *mts = nullptr, int midiChannel = -1) const noexcept
    {
        const double hz = noteToHz(midiNote, mts, midiChannel);
        return 69.0 + 12.0 * std::log2(std::max(1.0, hz) / 440.0);
    }

    double a4Hz() const noexcept { return a4Hz_; }
    double fineCents() const noexcept { return fineCents_; }
    bool isCustomLoaded() const noexcept { return customLoaded_; }
    const std::string &scaleName() const noexcept { return scaleName_; }

private:
    std::array<double, 128> hz_{};
    double a4Hz_ = 440.0;
    double fineCents_ = 0.0;
    bool customLoaded_ = false;
    std::string scaleName_ = "12-TET";
};

// Pure velocity / aftertouch curve shaping (-1 = soft/concave, 0 = linear, +1 = hard/convex).
inline float shapeCurve01(float x01, float curveNeg1To1) noexcept
{
    const float x = std::clamp(x01, 0.0f, 1.0f);
    const float c = std::clamp(curveNeg1To1, -1.0f, 1.0f);
    if (std::abs(c) < 1e-4f)
        return x;
    const float expVal = std::pow(2.5f, -c);
    return std::pow(x, expVal);
}

inline int shapeVelocity127(int vel1To127, float curveNeg1To1) noexcept
{
    if (vel1To127 <= 0)
        return 0;
    const float shaped = shapeCurve01(static_cast<float>(vel1To127) / 127.0f, curveNeg1To1);
    return std::clamp(static_cast<int>(std::lround(shaped * 127.0f)), 1, 127);
}

struct MacroTarget
{
    juce::String paramId;
    float depth = 0.0f; // -1.0..+1.0
    bool bipolar = false;
};

struct MacroSlot
{
    static constexpr int kMaxTargets = 4;
    juce::String name;
    float value = 0.0f; // 0..1
    std::array<MacroTarget, kMaxTargets> targets{};
};

enum class UiTheme : int
{
    Original = 0,
    DarkGraphite = 1,
    HighContrast = 2
};

enum class VoiceStealPriority : int
{
    Oldest = 0,
    Quietest = 1,
    Lowest = 2,
    Highest = 3
};

enum class NotePriorityMode : int
{
    Last = 0,
    Low = 1,
    High = 2
};

// Lock-free POD snapshot copied from ExtendedSettings to the audio thread.
struct RtSettings
{
    bool zeroLatencyMode = false;
    int realtimeQuality = 1;  // 0=1x, 1=2x, 2=4x
    int offlineQuality = 2;   // 0=1x, 1=2x, 2=4x
    int safetyBufferBlocks = 0;
    int dspClockPercent = 100;
    bool turboMidi = true;
    bool multicoreEnabled = true;

    bool ignoreProgramChange = false;
    int midiChannelFilter = 0; // 0=Omni, 1..16
    float velocityCurve = 0.0f;
    float aftertouchCurve = 0.0f;
    bool sustainInverted = false;
    int pitchBendRangeOverride = 0; // 0 = Patch Default

    bool mpeEnabled = false;
    bool mpeLowerZone = true;
    int mpeMemberChannels = 15;
    int mpePitchBendRange = 48;

    int polyphonyLimit = 0; // 0 = Engine default
    int voiceStealPriority = 0;
    int notePriority = 0;
    int scaleLockRoot = 0;
    int scaleLockType = 0;
    float vintageDrift = 0.15f;
    float voiceSpread = 0.0f;
    bool authenticDac = true;

    double masterTuneA4Hz = 440.0;
    double masterTuneCents = 0.0;

    int limiterMode = static_cast<int>(SafetyLimiter::Mode::Brickwall);
    float limiterCeilingDb = -0.3f;
    float masterVolumeDb = 0.0f;
    bool lockMasterSection = false;

    PostFxRack::Params postFx{};
};

// Unified settings model across all 22 OpenAM & open* VSTi instruments.
struct ExtendedSettings
{
    static constexpr int kNumMacros = 8;

    RtSettings rt{};
    bool useOpenGl = false;
    bool qwertyCaptureEnabled = false; // Default OFF in plugin formats so DAW shortcuts are never stolen
    float uiScale = 1.0f;
    UiTheme theme = UiTheme::Original;
    bool scrollWheelEnabled = true;
    bool tooltipsEnabled = true;
    bool hoverBarEnabled = true;
    bool keyboardVisible = true;
    juce::String userLibraryDir;
    juce::String sclFilePath;
    juce::String kbmFilePath;
    juce::String tunFilePath;
    std::array<MacroSlot, kNumMacros> macros{};

    ExtendedSettings()
    {
        for (int i = 0; i < kNumMacros; ++i)
            macros[static_cast<size_t>(i)].name = "Macro " + juce::String(i + 1);
    }

    std::unique_ptr<juce::XmlElement> toXml() const
    {
        auto xml = std::make_unique<juce::XmlElement>("OpenAMExtendedSettings");
        xml->setAttribute("version", 1);

        // Audio & Latency
        xml->setAttribute("zeroLatencyMode", rt.zeroLatencyMode);
        xml->setAttribute("realtimeQuality", rt.realtimeQuality);
        xml->setAttribute("offlineQuality", rt.offlineQuality);
        xml->setAttribute("safetyBufferBlocks", rt.safetyBufferBlocks);
        xml->setAttribute("dspClockPercent", rt.dspClockPercent);
        xml->setAttribute("turboMidi", rt.turboMidi);
        xml->setAttribute("multicoreEnabled", rt.multicoreEnabled);
        xml->setAttribute("useOpenGl", useOpenGl);
        xml->setAttribute("limiterMode", rt.limiterMode);
        xml->setAttribute("limiterCeilingDb", static_cast<double>(rt.limiterCeilingDb));
        xml->setAttribute("masterVolumeDb", static_cast<double>(rt.masterVolumeDb));
        xml->setAttribute("lockMasterSection", rt.lockMasterSection);

        // MIDI & MPE
        xml->setAttribute("ignoreProgramChange", rt.ignoreProgramChange);
        xml->setAttribute("midiChannelFilter", rt.midiChannelFilter);
        xml->setAttribute("velocityCurve", static_cast<double>(rt.velocityCurve));
        xml->setAttribute("aftertouchCurve", static_cast<double>(rt.aftertouchCurve));
        xml->setAttribute("sustainInverted", rt.sustainInverted);
        xml->setAttribute("pitchBendRangeOverride", rt.pitchBendRangeOverride);
        xml->setAttribute("mpeEnabled", rt.mpeEnabled);
        xml->setAttribute("mpeLowerZone", rt.mpeLowerZone);
        xml->setAttribute("mpeMemberChannels", rt.mpeMemberChannels);
        xml->setAttribute("mpePitchBendRange", rt.mpePitchBendRange);

        // Tuning & Voice
        xml->setAttribute("masterTuneA4Hz", rt.masterTuneA4Hz);
        xml->setAttribute("masterTuneCents", rt.masterTuneCents);
        xml->setAttribute("polyphonyLimit", rt.polyphonyLimit);
        xml->setAttribute("voiceStealPriority", rt.voiceStealPriority);
        xml->setAttribute("notePriority", rt.notePriority);
        xml->setAttribute("scaleLockRoot", rt.scaleLockRoot);
        xml->setAttribute("scaleLockType", rt.scaleLockType);
        xml->setAttribute("vintageDrift", static_cast<double>(rt.vintageDrift));
        xml->setAttribute("voiceSpread", static_cast<double>(rt.voiceSpread));
        xml->setAttribute("authenticDac", rt.authenticDac);
        xml->setAttribute("sclFilePath", sclFilePath);
        xml->setAttribute("kbmFilePath", kbmFilePath);
        xml->setAttribute("tunFilePath", tunFilePath);

        // Interface & Library
        xml->setAttribute("qwertyCaptureEnabled", qwertyCaptureEnabled);
        xml->setAttribute("uiScale", static_cast<double>(uiScale));
        xml->setAttribute("theme", static_cast<int>(theme));
        xml->setAttribute("scrollWheelEnabled", scrollWheelEnabled);
        xml->setAttribute("tooltipsEnabled", tooltipsEnabled);
        xml->setAttribute("hoverBarEnabled", hoverBarEnabled);
        xml->setAttribute("keyboardVisible", keyboardVisible);
        xml->setAttribute("userLibraryDir", userLibraryDir);

        // Macros
        auto *macrosXml = xml->createNewChildElement("Macros");
        for (int i = 0; i < kNumMacros; ++i) {
            const auto &m = macros[static_cast<size_t>(i)];
            auto *mEl = macrosXml->createNewChildElement("Macro");
            mEl->setAttribute("index", i);
            mEl->setAttribute("name", m.name);
            mEl->setAttribute("value", static_cast<double>(m.value));
            for (int t = 0; t < MacroSlot::kMaxTargets; ++t) {
                const auto &tgt = m.targets[static_cast<size_t>(t)];
                if (tgt.paramId.isEmpty())
                    continue;
                auto *tEl = mEl->createNewChildElement("Target");
                tEl->setAttribute("slot", t);
                tEl->setAttribute("paramId", tgt.paramId);
                tEl->setAttribute("depth", static_cast<double>(tgt.depth));
                tEl->setAttribute("bipolar", tgt.bipolar);
            }
        }

        if (auto fxXml = PostFxRack::toXml(rt.postFx))
            xml->addChildElement(fxXml.release());

        return xml;
    }

    void fromXml(const juce::XmlElement *xml)
    {
        if (xml == nullptr || !xml->hasTagName("OpenAMExtendedSettings"))
            return;

        rt.zeroLatencyMode = xml->getBoolAttribute("zeroLatencyMode", rt.zeroLatencyMode);
        rt.realtimeQuality = std::clamp(xml->getIntAttribute("realtimeQuality", rt.realtimeQuality), 0, 2);
        rt.offlineQuality = std::clamp(xml->getIntAttribute("offlineQuality", rt.offlineQuality), 0, 2);
        rt.safetyBufferBlocks = std::clamp(xml->getIntAttribute("safetyBufferBlocks", rt.safetyBufferBlocks), 0, 2);
        rt.dspClockPercent = std::clamp(xml->getIntAttribute("dspClockPercent", rt.dspClockPercent), 50, 150);
        rt.turboMidi = xml->getBoolAttribute("turboMidi", rt.turboMidi);
        rt.multicoreEnabled = xml->getBoolAttribute("multicoreEnabled", rt.multicoreEnabled);
        useOpenGl = xml->getBoolAttribute("useOpenGl", useOpenGl);
        rt.limiterMode = std::clamp(xml->getIntAttribute("limiterMode", rt.limiterMode), 0, 3);
        rt.limiterCeilingDb = static_cast<float>(std::clamp(xml->getDoubleAttribute("limiterCeilingDb", rt.limiterCeilingDb), -12.0, 0.0));
        rt.masterVolumeDb = static_cast<float>(std::clamp(xml->getDoubleAttribute("masterVolumeDb", rt.masterVolumeDb), -60.0, 12.0));
        rt.lockMasterSection = xml->getBoolAttribute("lockMasterSection", rt.lockMasterSection);

        rt.ignoreProgramChange = xml->getBoolAttribute("ignoreProgramChange", rt.ignoreProgramChange);
        rt.midiChannelFilter = std::clamp(xml->getIntAttribute("midiChannelFilter", rt.midiChannelFilter), 0, 16);
        rt.velocityCurve = static_cast<float>(std::clamp(xml->getDoubleAttribute("velocityCurve", rt.velocityCurve), -1.0, 1.0));
        rt.aftertouchCurve = static_cast<float>(std::clamp(xml->getDoubleAttribute("aftertouchCurve", rt.aftertouchCurve), -1.0, 1.0));
        rt.sustainInverted = xml->getBoolAttribute("sustainInverted", rt.sustainInverted);
        rt.pitchBendRangeOverride = std::clamp(xml->getIntAttribute("pitchBendRangeOverride", rt.pitchBendRangeOverride), 0, 48);
        rt.mpeEnabled = xml->getBoolAttribute("mpeEnabled", rt.mpeEnabled);
        rt.mpeLowerZone = xml->getBoolAttribute("mpeLowerZone", rt.mpeLowerZone);
        rt.mpeMemberChannels = std::clamp(xml->getIntAttribute("mpeMemberChannels", rt.mpeMemberChannels), 1, 15);
        rt.mpePitchBendRange = std::clamp(xml->getIntAttribute("mpePitchBendRange", rt.mpePitchBendRange), 1, 96);

        rt.masterTuneA4Hz = std::clamp(xml->getDoubleAttribute("masterTuneA4Hz", rt.masterTuneA4Hz), 415.0, 466.0);
        rt.masterTuneCents = std::clamp(xml->getDoubleAttribute("masterTuneCents", rt.masterTuneCents), -100.0, 100.0);
        rt.polyphonyLimit = std::clamp(xml->getIntAttribute("polyphonyLimit", rt.polyphonyLimit), 0, 64);
        rt.voiceStealPriority = std::clamp(xml->getIntAttribute("voiceStealPriority", rt.voiceStealPriority), 0, 3);
        rt.notePriority = std::clamp(xml->getIntAttribute("notePriority", rt.notePriority), 0, 2);
        rt.scaleLockRoot = std::clamp(xml->getIntAttribute("scaleLockRoot", rt.scaleLockRoot), 0, 11);
        rt.scaleLockType = std::clamp(xml->getIntAttribute("scaleLockType", rt.scaleLockType), 0, 11);
        rt.vintageDrift = static_cast<float>(std::clamp(xml->getDoubleAttribute("vintageDrift", rt.vintageDrift), 0.0, 1.0));
        rt.voiceSpread = static_cast<float>(std::clamp(xml->getDoubleAttribute("voiceSpread", rt.voiceSpread), 0.0, 1.0));
        rt.authenticDac = xml->getBoolAttribute("authenticDac", rt.authenticDac);
        sclFilePath = xml->getStringAttribute("sclFilePath", sclFilePath);
        kbmFilePath = xml->getStringAttribute("kbmFilePath", kbmFilePath);
        tunFilePath = xml->getStringAttribute("tunFilePath", tunFilePath);

        qwertyCaptureEnabled = xml->getBoolAttribute("qwertyCaptureEnabled", qwertyCaptureEnabled);
        uiScale = static_cast<float>(std::clamp(xml->getDoubleAttribute("uiScale", uiScale), 0.4, 2.0));
        theme = static_cast<UiTheme>(std::clamp(xml->getIntAttribute("theme", static_cast<int>(theme)), 0, 2));
        scrollWheelEnabled = xml->getBoolAttribute("scrollWheelEnabled", scrollWheelEnabled);
        tooltipsEnabled = xml->getBoolAttribute("tooltipsEnabled", tooltipsEnabled);
        hoverBarEnabled = xml->getBoolAttribute("hoverBarEnabled", hoverBarEnabled);
        keyboardVisible = xml->getBoolAttribute("keyboardVisible", keyboardVisible);
        userLibraryDir = xml->getStringAttribute("userLibraryDir", userLibraryDir);

        if (auto *macrosXml = xml->getChildByName("Macros")) {
            for (auto *mEl : macrosXml->getChildIterator()) {
                if (!mEl->hasTagName("Macro"))
                    continue;
                const int idx = mEl->getIntAttribute("index", -1);
                if (idx < 0 || idx >= kNumMacros)
                    continue;
                auto &m = macros[static_cast<size_t>(idx)];
                m.name = mEl->getStringAttribute("name", "Macro " + juce::String(idx + 1));
                m.value = static_cast<float>(std::clamp(mEl->getDoubleAttribute("value", 0.0), 0.0, 1.0));
                for (auto &tgt : m.targets)
                    tgt = {};
                for (auto *tEl : mEl->getChildIterator()) {
                    if (!tEl->hasTagName("Target"))
                        continue;
                    const int slot = tEl->getIntAttribute("slot", -1);
                    if (slot < 0 || slot >= MacroSlot::kMaxTargets)
                        continue;
                    auto &tgt = m.targets[static_cast<size_t>(slot)];
                    tgt.paramId = tEl->getStringAttribute("paramId");
                    tgt.depth = static_cast<float>(std::clamp(tEl->getDoubleAttribute("depth", 0.0), -1.0, 1.0));
                    tgt.bipolar = tEl->getBoolAttribute("bipolar", false);
                }
            }
        }

        if (auto *fxXml = xml->getChildByName("PostFxRack"))
            rt.postFx = PostFxRack::fromXml(fxXml);
    }

    static juce::File defaultsFile(const juce::String &pluginFolderName)
    {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile(pluginFolderName)
            .getChildFile("extended-preferences.xml");
    }

    bool saveDefaults(const juce::String &pluginFolderName, const juce::File &overrideFile = {}) const
    {
        const juce::File f = (overrideFile != juce::File()) ? overrideFile : defaultsFile(pluginFolderName);
        f.getParentDirectory().createDirectory();
        auto xml = toXml();
        if (xml == nullptr)
            return false;
        const auto text = xml->toString();
        juce::InterProcessLock lock("OpenAMSuite_Prefs_" + juce::String::toHexString(
                                        static_cast<juce::int64>(f.getFullPathName().hashCode64())));
        if (!lock.enter(250))
            return false;
        juce::TemporaryFile tmp(f);
        if (!tmp.getFile().replaceWithText(text))
            return false;
        return tmp.overwriteTargetFileWithTemporary();
    }

    bool loadDefaults(const juce::String &pluginFolderName, const juce::File &overrideFile = {})
    {
        const juce::File f = (overrideFile != juce::File()) ? overrideFile : defaultsFile(pluginFolderName);
        juce::String text;
        {
            juce::InterProcessLock lock("OpenAMSuite_Prefs_" + juce::String::toHexString(
                                            static_cast<juce::int64>(f.getFullPathName().hashCode64())));
            if (!lock.enter(250))
                return false;
            if (!f.existsAsFile())
                return false;
            text = f.loadFileAsString();
        }
        auto xml = juce::XmlDocument::parse(text);
        if (xml == nullptr)
            return false;
        fromXml(xml.get());
        return true;
    }
};

} // namespace suite
