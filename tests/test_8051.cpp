#include "emu/Cpu8051.h"
#include <cstdint>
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

    // 4. 16 KB RX FIFO: receive 15,734 bytes queued at once without truncation (checksum + XOR loop)
    {
        static_assert(Cpu8051::kRxFifoSize == 16384);
        check(Cpu8051::kRxFifoSize == 16384 && Cpu8051::kRxFifoMask == 16383,
              "Cpu8051 RX FIFO constants equal 16384 / 16383");

        Cpu8051 cpu;
        std::vector<uint8_t> rom(0x60, 0x00);
        int p = 0x00;
        auto emit = [&](std::initializer_list<uint8_t> b) { for (auto x : b) rom[size_t(p++)] = x; };
        emit({ 0x75, 0x87, 0x80 }); // PCON=0x80 (SMOD=1, 160 cyc/byte)
        emit({ 0x75, 0x89, 0x20 }); // TMOD=0x20 (Timer 1 Mode 2 auto-reload)
        emit({ 0x75, 0x8D, 0xFF }); // TH1=0xFF
        emit({ 0x75, 0x8B, 0xFF }); // TL1=0xFF
        emit({ 0x75, 0x98, 0x50 }); // SCON=0x50 (Mode 1, REN=1)
        emit({ 0x75, 0x88, 0x40 }); // TCON=0x40 (TR1=1)
        const int loopAddr = p;
        emit({ 0x30, 0x98, 0xFD }); // JNB RI, $
        emit({ 0xC2, 0x98 });       // CLR RI
        emit({ 0xE5, 0x99 });       // MOV A, SBUF
        emit({ 0xF8 });             // MOV R0, A
        emit({ 0x25, 0x30 });       // ADD A, 0x30 (sum lo)
        emit({ 0xF5, 0x30 });       // MOV 0x30, A
        emit({ 0xE4 });             // CLR A (preserves CY)
        emit({ 0x35, 0x31 });       // ADDC A, 0x31 (sum hi)
        emit({ 0xF5, 0x31 });       // MOV 0x31, A
        emit({ 0xE8 });             // MOV A, R0
        emit({ 0x65, 0x32 });       // XRL A, 0x32 (xor8)
        emit({ 0xF5, 0x32 });       // MOV 0x32, A
        emit({ 0x05, 0x33 });       // INC 0x33 (count lo)
        emit({ 0xE5, 0x33 });       // MOV A, 0x33
        emit({ 0x70, 0x02 });       // JNZ +2
        emit({ 0x05, 0x34 });       // INC 0x34 (count hi)
        emit({ 0x80, uint8_t(int8_t(loopAddr - (p + 2))) }); // SJMP loop

        cpu.loadRom(rom.data(), rom.size());
        constexpr uint16_t kCount = 15734;
        uint16_t expectedSum = 0;
        uint8_t expectedXor = 0;
        for (uint16_t i = 0; i < kCount; ++i) {
            const uint8_t b = uint8_t((i * 73u + 19u) & 0xFFu);
            expectedSum = uint16_t(expectedSum + b);
            expectedXor ^= b;
            cpu.feedUartRx(b);
        }
        cpu.runCycles(2700000);
        const uint16_t gotSum = uint16_t(cpu.iram(0x30) | (uint16_t(cpu.iram(0x31)) << 8));
        const uint8_t gotXor = cpu.iram(0x32);
        const uint16_t gotCount = uint16_t(cpu.iram(0x33) | (uint16_t(cpu.iram(0x34)) << 8));
        check(gotCount == kCount && gotSum == expectedSum && gotXor == expectedXor,
              "UART 16 KB RX FIFO delivers 15734 queued bytes without truncation");
    }

    // 5. UART RX overrun (RI == 1 discards 2nd byte) & deliverUartRxTimed with REN == 0
    {
        Cpu8051 cpu;
        std::vector<uint8_t> rom = {
            0x75, 0x87, 0x80, // PCON=0x80 (SMOD=1)
            0x75, 0x89, 0x20, // TMOD=0x20
            0x75, 0x8D, 0xFF, // TH1=0xFF
            0x75, 0x8B, 0xFF, // TL1=0xFF
            0x75, 0x98, 0x50, // SCON=0x50 (REN=1, IE=0 so RI stays set)
            0x75, 0x88, 0x40, // TCON=0x40 (TR1=1)
            0x80, 0xFE        // SJMP $
        };
        cpu.loadRom(rom.data(), rom.size());
        cpu.feedUartRx(0xA5);
        cpu.feedUartRx(0x5A);
        cpu.runCycles(1000);
        const auto st = cpu.saveState();
        check(st.sbufRx == 0xA5 && (st.scon & 0x01) != 0 && st.rxHead == st.rxTail && st.rxActive == 0,
              "UART RX overrun discards 2nd byte while RI == 1 and retains 1st byte");

        Cpu8051 cpuTimed;
        std::vector<uint8_t> romTimed = {
            0x75, 0x98, 0x40, // SCON=0x40 (Mode 1, REN=0)
            0x80, 0xFE        // SJMP $
        };
        cpuTimed.loadRom(romTimed.data(), romTimed.size());
        cpuTimed.runCycles(20);
        cpuTimed.deliverUartRxTimed(0x77);
        cpuTimed.runCycles(20);
        auto stOff = cpuTimed.saveState();
        const bool discarded = (stOff.scon & 0x01) == 0 && stOff.sbufRx == 0 && stOff.rxHead == stOff.rxTail;
        stOff.scon = 0x50; // Enable REN=1 and verify discarded byte was not queued
        cpuTimed.loadState(stOff);
        cpuTimed.runCycles(20);
        const auto stNoQueue = cpuTimed.saveState();
        cpuTimed.deliverUartRxTimed(0x88);
        const auto stOn = cpuTimed.saveState();
        check(discarded && (stNoQueue.scon & 0x01) == 0 && (stOn.scon & 0x01) != 0 && stOn.sbufRx == 0x88,
              "deliverUartRxTimed discards bytes when REN == 0 and latches when REN == 1");

        // deliverUartRxTimed overrun: RI == 1 discards 2nd byte even after CLR RI + Timer 1 overflows
        Cpu8051 cpuOvr;
        std::vector<uint8_t> romOvr = {
            0x75, 0x87, 0x80, // PCON=0x80 (SMOD=1)
            0x75, 0x89, 0x20, // TMOD=0x20
            0x75, 0x8D, 0xFF, // TH1=0xFF
            0x75, 0x8B, 0xFF, // TL1=0xFF
            0x75, 0x98, 0x50, // SCON=0x50 (Mode 1, REN=1)
            0x75, 0x88, 0x40, // TCON=0x40 (TR1=1)
            0x30, 0x98, 0xFD, // JNB RI, $
            0xC2, 0x98,       // CLR RI (must NOT re-latch a discarded overrun byte)
            0x80, 0xFE        // SJMP $
        };
        cpuOvr.loadRom(romOvr.data(), romOvr.size());
        cpuOvr.runCycles(40);
        cpuOvr.deliverUartRxTimed(0xA5);
        cpuOvr.deliverUartRxTimed(0x5A);
        const auto stOvrMid = cpuOvr.saveState();
        cpuOvr.runCycles(500);
        const auto stOvrAfter = cpuOvr.saveState();
        check(stOvrMid.sbufRx == 0xA5 && (stOvrMid.scon & 0x01) != 0 && stOvrMid.rxHead == stOvrMid.rxTail
                  && stOvrAfter.sbufRx == 0xA5 && (stOvrAfter.scon & 0x01) == 0 && stOvrAfter.rxHead == stOvrAfter.rxTail,
              "deliverUartRxTimed discards overrun byte while RI == 1 and never re-latches on CLR RI");
    }

    // 6. GATE0 & GATE1 pin gating (fast path and overflow slow path)
    {
        auto checkGate = [](bool isTimer1) -> bool {
            Cpu8051 cpu;
            const uint8_t tmod = isTimer1 ? 0x90 : 0x09;
            const uint8_t tlReg = isTimer1 ? 0x8B : 0x8A;
            const uint8_t thReg = isTimer1 ? 0x8D : 0x8C;
            const uint8_t trMask = isTimer1 ? 0x40 : 0x10;
            const uint8_t tfMask = isTimer1 ? 0x80 : 0x20;
            auto setPin = [&](bool high) {
                if (isTimer1) { cpu.setInt1Pin(high); return; }
                cpu.setInt0Pin(high);
            };
            std::vector<uint8_t> rom = {
                0x75, 0x89, tmod,
                0x75, tlReg, 0x00,
                0x75, thReg, 0x00,
                0x75, 0x88, trMask,
                0x80, 0xFE
            };
            cpu.loadRom(rom.data(), rom.size());
            setPin(false);
            cpu.runCycles(60);
            const auto st0 = cpu.saveState();
            const uint8_t tl0 = isTimer1 ? st0.tl1 : st0.tl0;
            const uint8_t th0 = isTimer1 ? st0.th1 : st0.th0;
            if (tl0 != 0 || th0 != 0 || (st0.tcon & tfMask) != 0) return false;

            setPin(true);
            cpu.runCycles(40);
            const auto st1 = cpu.saveState();
            const uint8_t tl1 = isTimer1 ? st1.tl1 : st1.tl0;
            if (tl1 == 0) return false;

            setPin(false);
            cpu.runCycles(40);
            auto st2 = cpu.saveState();
            const uint8_t tl2 = isTimer1 ? st2.tl1 : st2.tl0;
            if (tl2 != tl1) return false;

            // Slow-path overflow check right at 0xFFFE
            if (isTimer1) { st2.tl1 = 0xFE; st2.th1 = 0xFF; }
            if (!isTimer1) { st2.tl0 = 0xFE; st2.th0 = 0xFF; }
            st2.tcon = trMask;
            cpu.loadState(st2);
            setPin(false);
            cpu.runCycles(20);
            const auto st3 = cpu.saveState();
            if ((st3.tcon & tfMask) != 0 || (isTimer1 ? st3.tl1 : st3.tl0) != 0xFE) return false;

            setPin(true);
            cpu.runCycles(20);
            return (cpu.saveState().tcon & tfMask) != 0;
        };
        check(checkGate(false), "GATE0 halts Timer 0 while INT0 is low and resumes when high");
        check(checkGate(true), "GATE1 halts Timer 1 while INT1 is low and resumes when high");
    }

    // 7. Timer 0 Mode 3: TH0 split counting via TR1 -> TF1 while Timer 1 still clocks UART baud
    {
        Cpu8051 cpu;
        std::vector<uint8_t> txBytes;
        Cpu8051::Bus bus;
        bus.onUartTx = [&](uint8_t b) { txBytes.push_back(b); };
        cpu.setBus(bus);

        std::vector<uint8_t> rom(0x80, 0x00);
        rom[0x00] = 0x02; rom[0x01] = 0x00; rom[0x02] = 0x40; // LJMP 0x0040
        rom[0x1B] = 0x05; rom[0x1C] = 0x30; rom[0x1D] = 0x32; // TF1 ISR: INC 0x30; RETI
        int p = 0x40;
        auto emit = [&](std::initializer_list<uint8_t> b) { for (auto x : b) rom[size_t(p++)] = x; };
        emit({ 0x75, 0x89, 0x23 }); // TMOD=0x23 (T1 Mode 2, T0 Mode 3 split)
        emit({ 0x75, 0x8D, 0xFF }); // TH1=0xFF
        emit({ 0x75, 0x8B, 0xFF }); // TL1=0xFF
        emit({ 0x75, 0x8A, 0xF0 }); // TL0=0xF0
        emit({ 0x75, 0x8C, 0xF0 }); // TH0=0xF0
        emit({ 0x75, 0x98, 0x40 }); // SCON=0x40 (UART Mode 1)
        emit({ 0x75, 0xA8, 0x88 }); // IE=0x88 (EA | ET1)
        emit({ 0x75, 0x88, 0x00 }); // TCON=0x00 (TR0=0, TR1=0)
        emit({ 0x75, 0x99, 0x55 }); // MOV SBUF, #0x55 (verify T1 clocks UART with TR1=0)
        emit({ 0x80, 0xFE });       // SJMP $

        cpu.loadRom(rom.data(), rom.size());
        cpu.runCycles(400);
        auto st = cpu.saveState();
        const bool t1BaudOnly = txBytes.size() == 1 && txBytes[0] == 0x55
                             && cpu.iram(0x30) == 0 && st.th0 == 0xF0 && st.tl0 == 0xF0;
        st.tcon |= 0x40; // TR1=1 starts TH0 (TR0 stays 0 so TL0 stays frozen)
        cpu.loadState(st);
        cpu.runCycles(40);
        const auto stAfter = cpu.saveState();
        check(t1BaudOnly && cpu.iram(0x30) >= 1 && stAfter.tl0 == 0xF0,
              "Timer 0 Mode 3 clocks TH0 via TR1 -> TF1 while TR0 holds TL0 and T1 drives UART");
    }

    std::printf("=== 8031 Tests finished: %d failures ===\n", gFails);
    return gFails;
}
