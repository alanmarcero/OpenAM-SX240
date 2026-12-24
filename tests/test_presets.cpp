#include "emu/Sx240Board.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

int gFails = 0;

void check(bool ok, const char* msg) {
    std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", msg);
    if (!ok) ++gFails;
}

bool readBinaryFile(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize sz = f.tellg();
    if (sz <= 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize(size_t(sz));
    return bool(f.read(reinterpret_cast<char*>(out.data()), sz));
}

bool loadBankFile(int argc, char** argv, std::vector<uint8_t>& out) {
    if (argc > 1 && argv[1] != nullptr) {
        return readBinaryFile(argv[1], out);
    }
    static constexpr const char* kCandidates[] = {
        "presets/Alan_M_SX240_Bank_A.syx",
        "../presets/Alan_M_SX240_Bank_A.syx",
        "../../presets/Alan_M_SX240_Bank_A.syx"
    };
    for (const char* path : kCandidates) {
        if (readBinaryFile(path, out)) return true;
    }
    return false;
}

bool isValidPatchName(const std::string& name) {
    if (name.size() != 8) return false;
    return std::all_of(name.begin(), name.end(), [](unsigned char c) {
        return std::isdigit(c) != 0 || std::isupper(c) != 0;
    });
}

} // namespace

int main(int argc, char** argv) {
    using sx240::Sx240Board;
    std::printf("=== OpenAM-SX240 Bundled Preset Bank Tests ===\n");

    std::vector<uint8_t> raw;
    const bool loaded = loadBankFile(argc, argv, raw);
    check(loaded, "Read presets/Alan_M_SX240_Bank_A.syx");
    if (!loaded) return 1;

    constexpr size_t kExpectedBytes = size_t(Sx240Board::kNumPatches) * Sx240Board::kPatchFrameBytes;
    check(raw.size() == kExpectedBytes && raw.size() == 7008u,
          "Alan_M_SX240_Bank_A.syx is exactly 7,008 bytes (48 x 146 B)");
    if (raw.size() != kExpectedBytes) return 1;

    bool framingOk = true;
    bool dataBytesOk = true;
    bool unpackOk = true;
    bool checksumOk = true;
    bool namesOk = true;
    std::array<std::string, size_t(Sx240Board::kNumPatches)> expectedNames{};

    for (int slot = 0; slot < Sx240Board::kNumPatches; ++slot) {
        const uint8_t* f = raw.data() + size_t(slot) * Sx240Board::kPatchFrameBytes;
        if (f[0] != 0xF0 || f[1] != 0x40 || f[2] != 0x7E || f[3] != 0x06
            || f[4] != uint8_t(slot) || f[Sx240Board::kPatchFrameBytes - 1] != 0xF7) {
            framingOk = false;
        }
        std::array<uint8_t, Sx240Board::kPatchBytes> u{};
        for (size_t k = 0; k < Sx240Board::kPatchBytes; ++k) {
            const uint8_t lo = f[5 + k * 2];
            const uint8_t hi = f[6 + k * 2];
            if (lo > 0x0F || hi > 0x0F) dataBytesOk = false;
            u[k] = uint8_t(lo | (hi << 4));
        }
        uint8_t parsedSlot = 0xFF;
        std::array<uint8_t, Sx240Board::kPatchBytes> parsed{};
        if (!Sx240Board::unpackPatchSysexFrame(f, Sx240Board::kPatchFrameBytes, parsed.data(), &parsedSlot)
            || parsedSlot != uint8_t(slot) || parsed != u) {
            unpackOk = false;
        }
        uint8_t sum = 0;
        for (size_t i = 0; i < 0x45u; ++i) sum = uint8_t(sum + u[i]);
        if (u[0x45] != sum || Sx240Board::computePatchChecksum(u.data()) != u[0x45]) {
            checksumOk = false;
        }
        expectedNames[size_t(slot)] = Sx240Board::decodePatchName(u.data());
        if (!isValidPatchName(expectedNames[size_t(slot)])) {
            namesOk = false;
        }
    }

    check(framingOk, "All 48 frames have valid F0 40 7E 06 <slot:0..47> ... F7 framing");
    check(dataBytesOk, "All 140 payload nibbles per frame are strictly in 0x00..0x0F");
    check(unpackOk, "Sx240Board::unpackPatchSysexFrame matches raw lo-first nibble unpacking");
    check(checksumOk, "All 48 patches have valid internal NVRAM checksum u[0x45]");
    check(namesOk && expectedNames[0] == "BA01A101" && expectedNames[47] == "PLJP0864",
          "All 48 patch names decode cleanly (A-1 BA01A101 .. F-8 PLJP0864)");
    std::array<uint8_t, Sx240Board::kPatchBytes> symbols{};
    for (size_t pos = 0; pos < 8; ++pos) symbols[7 - pos] = uint8_t(0x24 + pos);
    check(Sx240Board::decodePatchName(symbols.data()) == "[]\"$%&<>",
          "Patch names decode codes 0x24..0x2B as the naming-key symbols [ ] \" $ % & < >");

    Sx240Board board;
    check(board.loadSysexToNvram(raw.data(), raw.size()) == Sx240Board::kNumPatches,
          "Sx240Board::loadSysexToNvram loads all 48 patches");
    bool nvramNamesOk = true;
    for (int slot = 0; slot < Sx240Board::kNumPatches; ++slot) {
        if (board.readNvramPatchName(slot) != expectedNames[size_t(slot)]) nvramNamesOk = false;
    }
    check(nvramNamesOk, "NVRAM patch names match decoded SysEx names across slots 0..47");
    check(board.exportPatchesSysex() == raw,
          "loadSysexToNvram -> exportPatchesSysex round-trips byte-for-byte");

    std::array<uint8_t, Sx240Board::kPatchBytes> dummy{};
    std::vector<uint8_t> badHeader(raw.begin(), raw.begin() + int(Sx240Board::kPatchFrameBytes));
    badHeader[1] = 0x41;
    std::vector<uint8_t> badEnd(raw.begin(), raw.begin() + int(Sx240Board::kPatchFrameBytes));
    badEnd.back() = 0xF0;
    std::vector<uint8_t> badSlot(raw.begin(), raw.begin() + int(Sx240Board::kPatchFrameBytes));
    badSlot[4] = 48;
    std::vector<uint8_t> badNibble(raw.begin(), raw.begin() + int(Sx240Board::kPatchFrameBytes));
    badNibble[5] = 0x10;
    check(!Sx240Board::unpackPatchSysexFrame(badHeader.data(), badHeader.size(), dummy.data())
          && !Sx240Board::unpackPatchSysexFrame(badEnd.data(), badEnd.size(), dummy.data())
          && !Sx240Board::unpackPatchSysexFrame(badSlot.data(), badSlot.size(), dummy.data())
          && !Sx240Board::unpackPatchSysexFrame(badNibble.data(), badNibble.size(), dummy.data()),
          "unpackPatchSysexFrame rejects bad header, terminator, slot index, and nibble");

    std::printf("=== Preset Bank Tests finished: %d failures ===\n", gFails);
    return gFails;
}
