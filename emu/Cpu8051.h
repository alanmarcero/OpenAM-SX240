#pragma once

#include <array>
#include <cstdint>
#include <functional>

namespace sx240 {

// Cycle-accurate Intel 8031 (MCS-51) microcontroller emulator.
// Clocked in machine cycles (1 Mcycle = 12 oscillator clocks = 1.0 us @ 12 MHz).
class Cpu8051 {
public:
    static constexpr int kRxFifoSize = 16384; // Handles full 7008 B factpres.syx + 8726 B factseq.syx
    static constexpr int kRxFifoMask = kRxFifoSize - 1;

    struct Bus {
        std::function<uint8_t(uint16_t addr)> readXram;
        std::function<void(uint16_t addr, uint8_t val)> writeXram;
        std::function<uint8_t(int port, uint8_t latch)> readPortPin;
        std::function<void(int port, uint8_t latch)> writePortLatch;
        std::function<void(uint8_t byte)> onUartTx;
    };

    Cpu8051();

    void setBus(Bus bus) { bus_ = std::move(bus); }
    void setFastXram(uint8_t* ptr, uint16_t base, uint16_t size,
                     uint16_t writeSkipBegin = 0, uint16_t writeSkipEnd = 0) noexcept {
        fastXram_ = ptr;
        fastXramBase_ = base;
        fastXramSize_ = size;
        fastWriteSkipBegin_ = writeSkipBegin;
        fastWriteSkipEnd_ = writeSkipEnd;
    }
    void loadRom(const uint8_t* data, size_t size);
    void reset();

    // Execute one instruction and advance timers/UART/interrupts by its exact machine cycles.
    // Returns number of machine cycles consumed (1..4).
    int step();

    // Run until at least `cycles` machine cycles have elapsed. Returns actual cycles run.
    int runCycles(int cycles);

    // Hardware pin stimuli
    void pulseInt0FallingEdge();
    void setInt0Pin(bool high);
    void setInt1Pin(bool high);

    // Enqueue a byte arriving on RXD (shifted in at UART baud rate)
    void feedUartRx(uint8_t byte);

    // Deliver a byte that has already been baud-timed by a connected transmitter (e.g. Master TXD -> Slave RXD).
    // Latches directly into SBUF/RI if REN==1 and RI==0, else discards (MCS-51 Mode 1 overrun / receiver disabled).
    void deliverUartRxTimed(uint8_t byte);

    // Inspection / debugging
    uint16_t pc() const { return pc_; }
    uint8_t acc() const { return acc_; }
    uint8_t bReg() const { return b_; }
    uint8_t psw() const { return getPsw(); }
    uint8_t sp() const { return sp_; }
    uint16_t dptr() const { return (uint16_t(dph_) << 8) | dpl_; }
    uint8_t portLatch(int p) const { return portLatch_[p & 3]; }
    uint8_t iram(uint8_t addr) const { return iram_[addr & 0x7F]; }
    uint64_t totalCycles() const { return totalCycles_; }
    bool hasRom() const { return romSize_ > 0; }
    size_t romSize() const { return romSize_; }
    bool uartBusy() const noexcept { return rxHead_ != rxTail_ || rxActive_ || txActive_; }

    // Serialization for state save/restore
    struct State {
        std::array<uint8_t, 128> iram{};
        uint16_t pc = 0;
        uint8_t sp = 0x07;
        uint8_t dpl = 0;
        uint8_t dph = 0;
        uint8_t pcon = 0;
        uint8_t tcon = 0;
        uint8_t tmod = 0;
        uint8_t tl0 = 0, th0 = 0;
        uint8_t tl1 = 0, th1 = 0;
        uint8_t scon = 0;
        uint8_t sbufRx = 0;
        uint8_t sbufTx = 0;
        uint8_t ie = 0;
        uint8_t ip = 0;
        uint8_t psw = 0;
        uint8_t acc = 0;
        uint8_t b = 0;
        std::array<uint8_t, 4> portLatch{ 0xFF, 0xFF, 0xFF, 0xFF };
        uint8_t irqInService = 0;
        uint8_t blockIrqOneInst = 0;
        uint8_t int0Pin = 1;
        uint8_t int1Pin = 1;
        uint8_t txActive = 0;
        int32_t txDivCounter = 0;
        int32_t txBitsLeft = 0;
        uint8_t txShiftByte = 0;
        std::array<uint8_t, kRxFifoSize> rxFifo{};
        int32_t rxHead = 0, rxTail = 0;
        uint8_t rxImmediateMode = 0;
        uint8_t rxActive = 0;
        int32_t rxDivCounter = 0;
        int32_t rxBitsLeft = 0;
        uint8_t rxShiftByte = 0;
        uint64_t totalCycles = 0;
    };

    State saveState() const {
        State s;
        s.iram = iram_;
        s.pc = pc_;
        s.sp = sp_;
        s.dpl = dpl_;
        s.dph = dph_;
        s.pcon = pcon_;
        s.tcon = tcon_;
        s.tmod = tmod_;
        s.tl0 = tl0_; s.th0 = th0_;
        s.tl1 = tl1_; s.th1 = th1_;
        s.scon = scon_;
        s.sbufRx = sbufRx_;
        s.sbufTx = sbufTx_;
        s.ie = ie_;
        s.ip = ip_;
        s.psw = psw_;
        s.acc = acc_;
        s.b = b_;
        s.portLatch = portLatch_;
        s.irqInService = irqInService_;
        s.blockIrqOneInst = blockIrqOneInst_ ? 1 : 0;
        s.int0Pin = int0Pin_ ? 1 : 0;
        s.int1Pin = int1Pin_ ? 1 : 0;
        s.txActive = txActive_ ? 1 : 0;
        s.txDivCounter = txDivCounter_;
        s.txBitsLeft = txBitsLeft_;
        s.txShiftByte = txShiftByte_;
        s.rxFifo = rxFifo_;
        s.rxHead = rxHead_;
        s.rxTail = rxTail_;
        s.rxImmediateMode = rxImmediateMode_ ? 1 : 0;
        s.rxActive = rxActive_ ? 1 : 0;
        s.rxDivCounter = rxDivCounter_;
        s.rxBitsLeft = rxBitsLeft_;
        s.rxShiftByte = rxShiftByte_;
        s.totalCycles = totalCycles_;
        return s;
    }

    void loadState(const State& s) {
        iram_ = s.iram;
        pc_ = s.pc;
        sp_ = s.sp;
        dpl_ = s.dpl;
        dph_ = s.dph;
        pcon_ = s.pcon;
        tcon_ = s.tcon;
        tmod_ = s.tmod;
        tl0_ = s.tl0; th0_ = s.th0;
        tl1_ = s.tl1; th1_ = s.th1;
        scon_ = s.scon;
        sbufRx_ = s.sbufRx;
        sbufTx_ = s.sbufTx;
        ie_ = s.ie;
        ip_ = s.ip;
        psw_ = s.psw;
        acc_ = s.acc;
        b_ = s.b;
        portLatch_ = s.portLatch;
        irqInService_ = s.irqInService;
        blockIrqOneInst_ = (s.blockIrqOneInst != 0);
        int0Pin_ = (s.int0Pin != 0);
        int1Pin_ = (s.int1Pin != 0);
        txActive_ = (s.txActive != 0);
        txDivCounter_ = s.txDivCounter;
        txBitsLeft_ = s.txBitsLeft;
        txShiftByte_ = s.txShiftByte;
        rxFifo_ = s.rxFifo;
        rxHead_ = s.rxHead & kRxFifoMask;
        rxTail_ = s.rxTail & kRxFifoMask;
        rxImmediateMode_ = (s.rxImmediateMode != 0);
        rxActive_ = (s.rxActive != 0);
        rxDivCounter_ = s.rxDivCounter;
        rxBitsLeft_ = s.rxBitsLeft;
        rxShiftByte_ = s.rxShiftByte;
        totalCycles_ = s.totalCycles;
    }

    void setPcForTest(uint16_t pc) { pc_ = pc; }

private:
    // ROM (up to 64 KB)
    std::array<uint8_t, 65536> rom_{};
    size_t romSize_ = 0;

    // Internal 128B RAM (8031)
    std::array<uint8_t, 128> iram_{};

    // Core registers / SFRs
    uint16_t pc_ = 0;
    uint8_t sp_ = 0x07;
    uint8_t dpl_ = 0;
    uint8_t dph_ = 0;
    uint8_t pcon_ = 0;
    uint8_t tcon_ = 0;
    uint8_t tmod_ = 0;
    uint8_t tl0_ = 0, th0_ = 0;
    uint8_t tl1_ = 0, th1_ = 0;
    uint8_t scon_ = 0;
    uint8_t sbufRx_ = 0;
    uint8_t sbufTx_ = 0;
    uint8_t ie_ = 0;
    uint8_t ip_ = 0;
    uint8_t psw_ = 0; // bit 0 (P) is computed dynamically from acc_
    uint8_t acc_ = 0;
    uint8_t b_ = 0;
    std::array<uint8_t, 4> portLatch_{ 0xFF, 0xFF, 0xFF, 0xFF };

    // Interrupt priority nesting state (2 levels: bit 0 = low active, bit 1 = high active)
    uint8_t irqInService_ = 0;
    bool blockIrqOneInst_ = false;
    bool int0Pin_ = true;
    bool int1Pin_ = true;

    // UART Mode 1 timing state (driven by Timer 1 overflows)
    bool txActive_ = false;
    int txDivCounter_ = 0;
    int txBitsLeft_ = 0;
    uint8_t txShiftByte_ = 0;

    std::array<uint8_t, kRxFifoSize> rxFifo_{};
    int rxHead_ = 0, rxTail_ = 0;
    bool rxImmediateMode_ = false;
    bool rxActive_ = false;
    int rxDivCounter_ = 0;
    int rxBitsLeft_ = 0;
    uint8_t rxShiftByte_ = 0;

    uint64_t totalCycles_ = 0;
    uint16_t romMask_ = 0;
    bool romPow2_ = false;
    uint8_t* fastXram_ = nullptr;
    uint16_t fastXramBase_ = 0;
    uint32_t fastXramSize_ = 0;
    uint16_t fastWriteSkipBegin_ = 0;
    uint16_t fastWriteSkipEnd_ = 0;
    Bus bus_{};

    // Helpers
    uint8_t fetchCode(uint16_t addr) const;
    uint8_t fetch8();
    uint16_t fetch16();

    uint8_t getPsw() const;
    uint8_t& regRef(int r);

    uint8_t readDirect(uint8_t addr, bool rmw = false);
    void writeDirect(uint8_t addr, uint8_t val);

    uint8_t readIndirect(uint8_t addr) const;
    void writeIndirect(uint8_t addr, uint8_t val);

    bool readBit(uint8_t bitAddr, bool rmw = false);
    void writeBit(uint8_t bitAddr, bool val);

    uint8_t readXram(uint16_t addr);
    void writeXram(uint16_t addr, uint8_t val);

    void push8(uint8_t val);
    uint8_t pop8();

    void doAdd(uint8_t val, bool withCarry);
    void doSubb(uint8_t val);
    void doDa();

    void tickPeripherals(int cycles);
    void tickTimer0();
    void tickTimer1();
    void onTimer1Overflow();
    bool checkInterrupts();
};

} // namespace sx240
