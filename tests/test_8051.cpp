#include "emu/Cpu8051.h"
#include <cstdio>
#include <vector>

using namespace sx240;

static int gFails = 0;
static void check(bool ok, const char* msg) {
    if (!ok) {
        std::printf("  [FAIL] %s\n", msg);
        ++gFails;
    } else {
        std::printf("  [ ok ] %s\n", msg);
    }
}

int main() {
    std::printf("=== Intel 8031 (MCS-51) CPU Unit Tests ===\n");

    // 1. ALU, flags, MUL, DIV, DA, XCHD, MOV direct->direct (0x85 src, dst order!)
    {
        Cpu8051 cpu;
        std::vector<uint8_t> rom = {
            0x74, 0x7F,       // MOV A, #0x7F
            0x24, 0x01,       // ADD A, #0x01 -> A=0x80, OV=1, AC=1, CY=0, P=1
            0xF5, 0x30,       // MOV 0x30, A
            0x85, 0xD0, 0x31, // MOV 0x31, PSW (src=0xD0, dst=0x31!)
            0x74, 0x15,       // MOV A, #0x15
            0x75, 0xF0, 0x10, // MOV B, #0x10
            0xA4,             // MUL AB -> A=0x50, B=0x01, OV=1
            0xF5, 0x32,       // MOV 0x32, A
            0x85, 0xF0, 0x33, // MOV 0x33, B
            0x74, 0x64,       // MOV A, #100
            0x75, 0xF0, 0x06, // MOV B, #6
            0x84,             // DIV AB -> A=16, B=4
            0xF5, 0x34,       // MOV 0x34, A
            0x85, 0xF0, 0x35, // MOV 0x35, B
            0x74, 0x29,       // MOV A, #0x29
            0x24, 0x18,       // ADD A, #0x18 -> 0x41, AC=1
            0xD4,             // DA A -> 0x47
            0xF5, 0x36,       // MOV 0x36, A
            0x74, 0x10,       // MOV A, #0x10
            0xC3,             // CLR C
            0x94, 0x20,       // SUBB A, #0x20 -> A=0xF0, CY=1
            0xF5, 0x37,
            0x85, 0xD0, 0x38,
            0x80, 0xFE        // SJMP $
        };
        cpu.loadRom(rom.data(), rom.size());
        cpu.runCycles(100);
        check(cpu.iram(0x30) == 0x80, "ADD 0x7F+1 == 0x80");
        check((cpu.iram(0x31) & 0xC5) == 0x45, "ADD flags OV=1 AC=1 CY=0 P=1");
        check(cpu.iram(0x32) == 0x50 && cpu.iram(0x33) == 0x01, "MUL 0x15*0x10 == 0x0150");
        check(cpu.iram(0x34) == 16 && cpu.iram(0x35) == 4, "DIV 100/6 == 16 rem 4");
        check(cpu.iram(0x36) == 0x47, "DA A: 0x29+0x18 == BCD 0x47");
        check(cpu.iram(0x37) == 0xF0 && (cpu.iram(0x38) & 0x80) != 0, "SUBB 0x10-0x20 == 0xF0, CY=1");
    }

    // 2. XRAM MOVX @DPTR, MOVX @R0 (via P2), MOVC @A+PC, bit ops & JBC
    {
        Cpu8051 cpu;
        uint8_t xram[65536] = {};
        Cpu8051::Bus bus;
        bus.readXram = [&](uint16_t a) { return xram[a]; };
        bus.writeXram = [&](uint16_t a, uint8_t v) { xram[a] = v; };
        cpu.setBus(bus);

        std::vector<uint8_t> rom = {
            0x90, 0x12, 0x34, // MOV DPTR, #0x1234
            0x74, 0xAB,       // MOV A, #0xAB
            0xF0,             // MOVX @DPTR, A
            0x75, 0xA0, 0x12, // MOV P2, #0x12
            0x78, 0x34,       // MOV R0, #0x34
            0xE2,             // MOVX A, @R0 -> reads xram[0x1234] = 0xAB
            0xF5, 0x40,       // MOV 0x40, A
            0x74, 0x03,       // MOV A, #3
            0x83,             // MOVC A, @A+PC (PC is 0x11 -> reads rom[0x14] = 0x5A)
            0x80, 0x02,       // SJMP +2 (skip 2 table bytes)
            0x11, 0x5A,       // table bytes at 0x13, 0x14
            0xF5, 0x41,       // MOV 0x41, A
            0xD2, 0x05,       // SETB 0x20.5
            0x10, 0x05, 0x02, // JBC 0x20.5, +2 (clears bit and jumps!)
            0x74, 0xFF,       // skipped
            0x80, 0xFE
        };
        cpu.loadRom(rom.data(), rom.size());
        cpu.runCycles(80);
        check(xram[0x1234] == 0xAB && cpu.iram(0x40) == 0xAB, "MOVX @DPTR write and MOVX @R0 (P2) read");
        check(cpu.iram(0x41) == 0x5A, "MOVC A, @A+PC offset past opcode");
        check(cpu.iram(0x20) == 0x00 && cpu.acc() == 0x5A, "JBC clears bit and jumps");
    }

    // 3. Timer 0 interrupt + Timer 1 UART TX/RX @ 31,250 bps (TH1=0xFF) + Priority preemption
    {
        Cpu8051 cpu;
        std::vector<uint8_t> txBytes;
        Cpu8051::Bus bus;
        bus.onUartTx = [&](uint8_t b) { txBytes.push_back(b); };
        cpu.setBus(bus);

        std::vector<uint8_t> rom(0x100, 0x00);
        // 0000: LJMP 0x0040
        rom[0x00] = 0x02; rom[0x01] = 0x00; rom[0x02] = 0x40;
        // 000B (TF0): INC 0x30; RETI
        rom[0x0B] = 0x05; rom[0x0C] = 0x30; rom[0x0D] = 0x32;
        // 0023 (UART): JBC RI, +4; CLR TI; RETI; MOV 0x31, SBUF; RETI
        rom[0x23] = 0x10; rom[0x24] = 0x98; rom[0x25] = 0x03;
        rom[0x26] = 0xC2; rom[0x27] = 0x99; rom[0x28] = 0x32;
        rom[0x29] = 0x85; rom[0x2A] = 0x99; rom[0x2B] = 0x31; rom[0x2C] = 0x32;
        // 0040: init TMOD=0x21, TH1=0xFF, TL1=0xFF, TH0=0xFF, TL0=0xF0, SCON=0x50, IP=0x10, IE=0x92, TCON=0x50
        int p = 0x40;
        auto emit = [&](std::initializer_list<uint8_t> b) { for (auto x : b) rom[p++] = x; };
        emit({ 0x75, 0x89, 0x21 }); // TMOD=0x21
        emit({ 0x75, 0x8D, 0xFF }); // TH1=0xFF
        emit({ 0x75, 0x8B, 0xFF }); // TL1=0xFF
        emit({ 0x75, 0x8C, 0xFF }); // TH0=0xFF
        emit({ 0x75, 0x8A, 0xF0 }); // TL0=0xF0 (overflows in 16 cycles)
        emit({ 0x75, 0x98, 0x50 }); // SCON=0x50
        emit({ 0x75, 0xB8, 0x10 }); // IP=0x10 (Serial high)
        emit({ 0x75, 0xA8, 0x92 }); // IE=0x92 (EA|ES|ET0)
        emit({ 0x75, 0x88, 0x50 }); // TCON=0x50 (TR1|TR0)
        emit({ 0x75, 0x99, 0x90 }); // MOV SBUF, #0x90 (MIDI Note On)
        emit({ 0x80, 0xFE });       // SJMP $

        cpu.loadRom(rom.data(), rom.size());
        cpu.feedUartRx(0xC3);
        cpu.runCycles(500);
        check(cpu.iram(0x30) >= 1, "Timer 0 ISR fired");
        check(txBytes.size() == 1 && txBytes[0] == 0x90, "UART Mode 1 TX byte @ 31250 bps (320 us)");
        check(cpu.iram(0x31) == 0xC3, "UART Mode 1 RX byte delivered to ISR");
    }

    std::printf("=== 8031 Tests finished: %d failures ===\n", gFails);
    return gFails;
}
