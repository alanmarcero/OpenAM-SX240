#pragma once

#include <array>
#include <cstdint>
#include <functional>

namespace sx240 {

// Cycle-accurate Intel 8031 (MCS-51) microcontroller emulator.
// Clocked in machine cycles (1 Mcycle = 12 oscillator clocks = 1.0 us @ 12 MHz).
class Cpu8051 {
public:
    struct Bus {
        std::function<uint8_t(uint16_t addr)> readXram;
        std::function<void(uint16_t addr, uint8_t val)> writeXram;
        std::function<uint8_t(int port, uint8_t latch)> readPortPin;
        std::function<void(int port, uint8_t latch)> writePortLatch;
        std::function<void(uint8_t byte)> onUartTx;
    };

    Cpu8051();

    void setBus(Bus bus) { bus_ = std::move(bus); }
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
    // Latches directly into SBUF/RI if RI==0, else queues in FIFO to deliver as soon as RI clears.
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

    // Serialization for state save/restore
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

    static constexpr int kRxFifoMask = 1023;
    std::array<uint8_t, 1024> rxFifo_{};
    int rxHead_ = 0, rxTail_ = 0;
    bool rxImmediateMode_ = false;
    bool rxActive_ = false;
    int rxDivCounter_ = 0;
    int rxBitsLeft_ = 0;
    uint8_t rxShiftByte_ = 0;

    uint64_t totalCycles_ = 0;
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
