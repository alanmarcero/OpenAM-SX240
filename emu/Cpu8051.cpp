#include "Cpu8051.h"
#include <algorithm>
#include <cstring>

namespace sx240 {

namespace {
constexpr uint8_t kParityTable[256] = {
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0
};

// Exact Intel 8051 machine cycle table for all 256 opcodes.
constexpr uint8_t kCycles[256] = {
//  0 1 2 3 4 5 6 7 8 9 A B C D E F
    1,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1, // 0x00
    2,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1, // 0x10
    2,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1, // 0x20
    2,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1, // 0x30
    2,2,1,2,1,1,1,1,1,1,1,1,1,1,1,1, // 0x40
    2,2,1,2,1,1,1,1,1,1,1,1,1,1,1,1, // 0x50
    2,2,1,2,1,1,1,1,1,1,1,1,1,1,1,1, // 0x60
    2,2,2,2,1,2,1,1,1,1,1,1,1,1,1,1, // 0x70
    2,2,2,2,4,2,2,2,2,2,2,2,2,2,2,2, // 0x80
    2,2,2,2,1,1,1,1,1,1,1,1,1,1,1,1, // 0x90
    2,2,1,2,4,1,2,2,2,2,2,2,2,2,2,2, // 0xA0
    2,2,1,1,2,2,2,2,2,2,2,2,2,2,2,2, // 0xB0
    2,2,1,1,1,1,1,1,1,1,1,1,1,1,1,1, // 0xC0
    2,2,1,1,1,2,1,1,2,2,2,2,2,2,2,2, // 0xD0
    2,2,2,2,1,1,1,1,1,1,1,1,1,1,1,1, // 0xE0
    2,2,2,2,1,1,1,1,1,1,1,1,1,1,1,1  // 0xF0
};
} // namespace

Cpu8051::Cpu8051() {
    rom_.fill(0xFF);
    reset();
}

void Cpu8051::loadRom(const uint8_t* data, size_t size) {
    rom_.fill(0xFF);
    romSize_ = std::min(size, rom_.size());
    romPow2_ = (romSize_ > 0) && ((romSize_ & (romSize_ - 1)) == 0);
    romMask_ = romPow2_ ? uint16_t(romSize_ - 1) : 0u;
    if (data && romSize_ > 0) {
        std::memcpy(rom_.data(), data, romSize_);
    }
    reset();
}

void Cpu8051::reset() {
    iram_.fill(0);
    pc_ = 0x0000;
    sp_ = 0x07;
    dpl_ = 0;
    dph_ = 0;
    pcon_ = 0;
    tcon_ = 0;
    tmod_ = 0;
    tl0_ = th0_ = 0;
    tl1_ = th1_ = 0;
    scon_ = 0;
    sbufRx_ = 0;
    sbufTx_ = 0;
    ie_ = 0;
    ip_ = 0;
    psw_ = 0;
    acc_ = 0;
    b_ = 0;
    portLatch_ = { 0xFF, 0xFF, 0xFF, 0xFF };
    irqInService_ = 0;
    blockIrqOneInst_ = false;
    int0Pin_ = true;
    int1Pin_ = true;
    txActive_ = false;
    txDivCounter_ = 0;
    txBitsLeft_ = 0;
    rxHead_ = rxTail_ = 0;
    rxImmediateMode_ = false;
    rxActive_ = false;
    rxDivCounter_ = 0;
    rxBitsLeft_ = 0;
    totalCycles_ = 0;
}

uint8_t Cpu8051::fetchCode(uint16_t addr) const {
    if (romPow2_) return rom_[addr & romMask_];
    return addr < romSize_ ? rom_[addr] : (romSize_ == 0 ? 0x00 : 0xFF);
}

uint8_t Cpu8051::fetch8() {
    return fetchCode(pc_++);
}

uint16_t Cpu8051::fetch16() {
    uint8_t hi = fetch8();
    uint8_t lo = fetch8();
    return (uint16_t(hi) << 8) | lo;
}

uint8_t Cpu8051::getPsw() const {
    return (psw_ & 0xFE) | kParityTable[acc_];
}

uint8_t& Cpu8051::regRef(int r) {
    uint8_t bank = (psw_ >> 3) & 0x03;
    return iram_[(bank << 3) | (r & 0x07)];
}

uint8_t Cpu8051::readDirect(uint8_t addr, bool rmw) {
    if (addr < 0x80) return iram_[addr];
    switch (addr) {
        case 0x80: return (rmw || !bus_.readPortPin) ? portLatch_[0] : (portLatch_[0] & bus_.readPortPin(0, portLatch_[0]));
        case 0x81: return sp_;
        case 0x82: return dpl_;
        case 0x83: return dph_;
        case 0x87: return pcon_;
        case 0x88: return tcon_;
        case 0x89: return tmod_;
        case 0x8A: return tl0_;
        case 0x8B: return tl1_;
        case 0x8C: return th0_;
        case 0x8D: return th1_;
        case 0x90: return (rmw || !bus_.readPortPin) ? portLatch_[1] : (portLatch_[1] & bus_.readPortPin(1, portLatch_[1]));
        case 0x98: return scon_;
        case 0x99: return sbufRx_;
        case 0xA0: return (rmw || !bus_.readPortPin) ? portLatch_[2] : (portLatch_[2] & bus_.readPortPin(2, portLatch_[2]));
        case 0xA8: return ie_;
        case 0xB0: return (rmw || !bus_.readPortPin) ? portLatch_[3] : (portLatch_[3] & bus_.readPortPin(3, portLatch_[3]));
        case 0xB8: return ip_;
        case 0xD0: return getPsw();
        case 0xE0: return acc_;
        case 0xF0: return b_;
        default: return 0xFF;
    }
}

void Cpu8051::writeDirect(uint8_t addr, uint8_t val) {
    if (addr < 0x80) {
        iram_[addr] = val;
        return;
    }
    switch (addr) {
        case 0x80: portLatch_[0] = val; if (bus_.writePortLatch) bus_.writePortLatch(0, val); break;
        case 0x81: sp_ = val; break;
        case 0x82: dpl_ = val; break;
        case 0x83: dph_ = val; break;
        case 0x87: pcon_ = val; break;
        case 0x88: tcon_ = val; break;
        case 0x89: tmod_ = val; break;
        case 0x8A: tl0_ = val; break;
        case 0x8B: tl1_ = val; break;
        case 0x8C: th0_ = val; break;
        case 0x8D: th1_ = val; break;
        case 0x90: portLatch_[1] = val; if (bus_.writePortLatch) bus_.writePortLatch(1, val); break;
        case 0x98:
            scon_ = val;
            if (rxImmediateMode_ && !(scon_ & 0x01) && (scon_ & 0x10) && rxTail_ != rxHead_) {
                sbufRx_ = rxFifo_[rxTail_];
                rxTail_ = (rxTail_ + 1) & kRxFifoMask;
                scon_ |= 0x01;
            }
            break;
        case 0x99:
            if (txActive_ && txBitsLeft_ <= 1) {
                if (bus_.onUartTx) bus_.onUartTx(txShiftByte_);
            }
            sbufTx_ = val;
            txShiftByte_ = val;
            txActive_ = true;
            txDivCounter_ = 0;
            txBitsLeft_ = 10; // start + 8 data + stop bit
            break;
        case 0xA0: portLatch_[2] = val; if (bus_.writePortLatch) bus_.writePortLatch(2, val); break;
        case 0xA8: ie_ = val; blockIrqOneInst_ = true; break;
        case 0xB0: portLatch_[3] = val; if (bus_.writePortLatch) bus_.writePortLatch(3, val); break;
        case 0xB8: ip_ = val; blockIrqOneInst_ = true; break;
        case 0xD0: psw_ = val; break;
        case 0xE0: acc_ = val; break;
        case 0xF0: b_ = val; break;
        default: break;
    }
}

uint8_t Cpu8051::readIndirect(uint8_t addr) const {
    return addr < 0x80 ? iram_[addr] : 0xFF;
}

void Cpu8051::writeIndirect(uint8_t addr, uint8_t val) {
    if (addr < 0x80) iram_[addr] = val;
}

bool Cpu8051::readBit(uint8_t bitAddr, bool rmw) {
    uint8_t byteAddr = (bitAddr < 0x80) ? uint8_t(0x20 + (bitAddr >> 3)) : uint8_t(bitAddr & 0xF8);
    uint8_t mask = uint8_t(1u << (bitAddr & 7));
    return (readDirect(byteAddr, rmw) & mask) != 0;
}

void Cpu8051::writeBit(uint8_t bitAddr, bool val) {
    uint8_t byteAddr = (bitAddr < 0x80) ? uint8_t(0x20 + (bitAddr >> 3)) : uint8_t(bitAddr & 0xF8);
    uint8_t mask = uint8_t(1u << (bitAddr & 7));
    uint8_t cur = readDirect(byteAddr, true);
    if (val) cur |= mask;
    else cur &= uint8_t(~mask);
    writeDirect(byteAddr, cur);
}

uint8_t Cpu8051::readXram(uint16_t addr) {
    return bus_.readXram ? bus_.readXram(addr) : 0xFF;
}

void Cpu8051::writeXram(uint16_t addr, uint8_t val) {
    if (bus_.writeXram) bus_.writeXram(addr, val);
}

void Cpu8051::push8(uint8_t val) {
    sp_ = uint8_t(sp_ + 1);
    writeIndirect(sp_, val);
}

uint8_t Cpu8051::pop8() {
    uint8_t val = readIndirect(sp_);
    sp_ = uint8_t(sp_ - 1);
    return val;
}

void Cpu8051::doAdd(uint8_t val, bool withCarry) {
    uint16_t c = (withCarry && (psw_ & 0x80)) ? 1 : 0;
    uint16_t a = acc_;
    uint16_t b = val;
    uint16_t sum = a + b + c;
    uint16_t lowSum = (a & 0x0F) + (b & 0x0F) + c;
    uint16_t sum7 = (a & 0x7F) + (b & 0x7F) + c;
    bool cy = sum > 0xFF;
    bool ac = lowSum > 0x0F;
    bool ov = ((sum7 >> 7) ^ (sum >> 8)) & 1;

    psw_ = uint8_t((psw_ & 0x3B) | (cy ? 0x80 : 0) | (ac ? 0x40 : 0) | (ov ? 0x04 : 0));
    acc_ = uint8_t(sum);
}

void Cpu8051::doSubb(uint8_t val) {
    int c = (psw_ & 0x80) ? 1 : 0;
    int a = acc_;
    int b = val;
    int diff = a - b - c;
    bool cy = diff < 0;
    bool ac = ((a & 0x0F) - (b & 0x0F) - c) < 0;
    int diff7 = (a & 0x7F) - (b & 0x7F) - c;
    bool b6 = diff7 < 0;
    bool ov = (b6 != cy);

    psw_ = uint8_t((psw_ & 0x3B) | (cy ? 0x80 : 0) | (ac ? 0x40 : 0) | (ov ? 0x04 : 0));
    acc_ = uint8_t(diff);
}

void Cpu8051::doDa() {
    uint16_t a = acc_;
    bool cy = (psw_ & 0x80) != 0;
    bool ac = (psw_ & 0x40) != 0;
    if ((a & 0x0F) > 9 || ac) {
        a += 6;
        if (a > 0xFF) cy = true;
    }
    if (((a >> 4) & 0x0F) > 9 || cy) {
        a += 0x60;
        if (a > 0xFF) cy = true;
    }
    acc_ = uint8_t(a);
    if (cy) psw_ |= 0x80;
    else psw_ &= ~0x80;
}

void Cpu8051::pulseInt0FallingEdge() {
    // Latch IE0 (TCON.1) on falling edge
    tcon_ |= 0x02;
}

void Cpu8051::setInt0Pin(bool high) {
    if (int0Pin_ && !high) {
        tcon_ |= 0x02; // falling edge sets IE0
    }
    int0Pin_ = high;
}

void Cpu8051::setInt1Pin(bool high) {
    if (int1Pin_ && !high) {
        tcon_ |= 0x08; // falling edge sets IE1
    }
    int1Pin_ = high;
}

void Cpu8051::feedUartRx(uint8_t byte) {
    rxImmediateMode_ = false;
    int next = (rxHead_ + 1) & kRxFifoMask;
    if (next != rxTail_) {
        rxFifo_[rxHead_] = byte;
        rxHead_ = next;
    }
}

void Cpu8051::deliverUartRxTimed(uint8_t byte) {
    rxImmediateMode_ = true;
    if (!(scon_ & 0x10)) return; // REN == 0: receiver disabled, discard byte
    if (!(scon_ & 0x01) && rxTail_ == rxHead_) {
        sbufRx_ = byte;
        scon_ |= 0x01; // RI = 1
        return;
    }
    int next = (rxHead_ + 1) & kRxFifoMask;
    if (next != rxTail_) {
        rxFifo_[rxHead_] = byte;
        rxHead_ = next;
    }
}

void Cpu8051::tickTimer0() {
    if (!(tcon_ & 0x10)) return;             // TR0 == 0
    if (tmod_ & 0x04) return;                // C/T0 counter mode (not driven internally)
    if ((tmod_ & 0x08) && !int0Pin_) return; // GATE0 == 1 and INT0 == 0
    uint8_t mode = tmod_ & 0x03;
    if (mode == 0) {
        // 13-bit timer
        uint16_t v = uint16_t((uint16_t(th0_) << 5) | (tl0_ & 0x1F));
        v = (v + 1) & 0x1FFF;
        if (v == 0) tcon_ |= 0x20; // TF0
        tl0_ = uint8_t((tl0_ & 0xE0) | (v & 0x1F));
        th0_ = uint8_t(v >> 5);
    } else if (mode == 1) {
        // 16-bit timer
        if (++tl0_ == 0) {
            if (++th0_ == 0) {
                tcon_ |= 0x20; // TF0
            }
        }
    } else if (mode == 2) {
        // 8-bit auto-reload
        if (++tl0_ == 0) {
            tl0_ = th0_;
            tcon_ |= 0x20; // TF0
        }
    } else {
        // Mode 3 split timer: TL0 uses TR0/TF0
        if (++tl0_ == 0) tcon_ |= 0x20;
    }
}

void Cpu8051::tickTimer1() {
    const bool t0Mode3 = (tmod_ & 0x03) == 3;
    if (!t0Mode3 && !(tcon_ & 0x40)) return; // TR1 == 0 (owned by TH0 in T0 Mode 3)
    if (tmod_ & 0x40) return;                // C/T1 counter mode
    if ((tmod_ & 0x80) && !int1Pin_) return; // GATE1 == 1 and INT1 == 0
    const uint8_t mode = (tmod_ >> 4) & 0x03;
    bool overflow = false;
    switch (mode) {
        case 0: {
            uint16_t v = uint16_t((uint16_t(th1_) << 5) | (tl1_ & 0x1F));
            v = (v + 1) & 0x1FFF;
            overflow = (v == 0);
            tl1_ = uint8_t((tl1_ & 0xE0) | (v & 0x1F));
            th1_ = uint8_t(v >> 5);
            break;
        }
        case 1:
            overflow = (++tl1_ == 0 && ++th1_ == 0);
            break;
        case 2:
            if (++tl1_ == 0) {
                tl1_ = th1_;
                overflow = true;
            }
            break;
        default:
            return;
    }
    if (!overflow) return;
    if (!t0Mode3) tcon_ |= 0x80; // TF1 (owned by TH0 in T0 Mode 3)
    onTimer1Overflow();
}

void Cpu8051::onTimer1Overflow() {
    // UART Mode 1 (SM0=0, SM1=1) and Mode 3 (SM0=1, SM1=1) baud generator:
    // Bit period = (SMOD ? 16 : 32) Timer 1 overflows.
    uint8_t uartMode = (scon_ >> 6) & 0x03;
    if (uartMode != 1 && uartMode != 3) return;
    int div = (pcon_ & 0x80) ? 16 : 32;

    if (txActive_) {
        if (++txDivCounter_ >= div) {
            txDivCounter_ = 0;
            if (--txBitsLeft_ <= 0) {
                txActive_ = false;
                scon_ |= 0x02; // TI = 1
                if (bus_.onUartTx) bus_.onUartTx(txShiftByte_);
            }
        }
    }

    if (rxImmediateMode_) {
        if (!(scon_ & 0x01) && (scon_ & 0x10) && rxTail_ != rxHead_) {
            sbufRx_ = rxFifo_[rxTail_];
            rxTail_ = (rxTail_ + 1) & kRxFifoMask;
            scon_ |= 0x01;
        }
        return;
    }

    if (!rxActive_) {
        if (rxTail_ != rxHead_ && (scon_ & 0x10)) { // REN = 1
            rxShiftByte_ = rxFifo_[rxTail_];
            rxTail_ = (rxTail_ + 1) & kRxFifoMask;
            rxActive_ = true;
            rxDivCounter_ = 0;
            rxBitsLeft_ = 10;
        }
    } else {
        if (++rxDivCounter_ >= div) {
            rxDivCounter_ = 0;
            if (--rxBitsLeft_ <= 0) {
                rxActive_ = false;
                if ((scon_ & 0x10) && !(scon_ & 0x01)) { // REN enabled and RI == 0 (discard on overrun)
                    sbufRx_ = rxShiftByte_;
                    scon_ |= 0x01; // RI = 1
                }
            }
        }
    }
}

void Cpu8051::tickPeripherals(int cycles) {
    totalCycles_ += uint64_t(cycles);
    // Level-triggered INT0/INT1 pins are constant across a single instruction's cycles
    if (!(tcon_ & 0x01)) {
        if (!int0Pin_) tcon_ |= 0x02;
        else tcon_ &= ~0x02;
    }
    if (!(tcon_ & 0x04)) {
        if (!int1Pin_) tcon_ |= 0x08;
        else tcon_ &= ~0x08;
    }
    const uint8_t t0Mode = tmod_ & 0x03;
    const uint8_t t1Mode = (tmod_ >> 4) & 0x03;
    const bool t0Mode3 = (t0Mode == 3);
    const bool gate0Ok = !(tmod_ & 0x08) || int0Pin_;
    const bool gate1Ok = !(tmod_ & 0x80) || int1Pin_;
    const bool t0Run = ((tcon_ & 0x10) != 0) && ((tmod_ & 0x04) == 0) && gate0Ok;
    const bool t0Th0Run = t0Mode3 && ((tcon_ & 0x40) != 0);
    const bool t1Run = (t0Mode3 || ((tcon_ & 0x40) != 0)) && ((tmod_ & 0x40) == 0) && gate1Ok && (t1Mode != 3);
    if (!t0Run && !t0Th0Run && !t1Run) return;
    const bool t0Fast = !t0Run || ((t0Mode != 0) && (int(tl0_) + cycles < 256));
    const bool t0Th0Fast = !t0Th0Run || (int(th0_) + cycles < 256);
    const bool t1Fast = !t1Run || ((t1Mode != 0) && (int(tl1_) + cycles < 256));
    if (t0Fast && t0Th0Fast && t1Fast) {
        if (t0Run) tl0_ = uint8_t(tl0_ + cycles);
        if (t0Th0Run) th0_ = uint8_t(th0_ + cycles);
        if (t1Run) tl1_ = uint8_t(tl1_ + cycles);
        return;
    }
    for (int i = 0; i < cycles; ++i) {
        if (t0Run) tickTimer0();
        if (t0Th0Run && ++th0_ == 0) tcon_ |= 0x80; // TF1 (owned by TH0 in T0 Mode 3)
        if (t1Run) tickTimer1();
    }
}

bool Cpu8051::checkInterrupts() {
    if (blockIrqOneInst_) {
        blockIrqOneInst_ = false;
        return false;
    }
    if (!(ie_ & 0x80)) return false; // EA == 0
    if (irqInService_ & 0x02) return false; // High priority ISR already active

    const uint8_t pend = static_cast<uint8_t>(
        ((tcon_ & 0x02) >> 1) | ((tcon_ & 0x20) >> 4) |
        ((tcon_ & 0x08) >> 1) | ((tcon_ & 0x80) >> 4) |
        ((scon_ & 0x03) ? 0x10 : 0));
    if ((pend & ie_) == 0) return false;

    // Pending flags in exact 8051 polling order: IE0, TF0, IE1, TF1, RI|TI
    struct IrqSrc {
        uint8_t ieMask;
        uint16_t vector;
        bool pending;
        int clearKind; // 0=none, 1=IE0(if edge), 2=TF0, 3=IE1(if edge), 4=TF1
    };
    IrqSrc srcs[5] = {
        { 0x01, 0x0003, (tcon_ & 0x02) != 0, 1 },
        { 0x02, 0x000B, (tcon_ & 0x20) != 0, 2 },
        { 0x04, 0x0013, (tcon_ & 0x08) != 0, 3 },
        { 0x08, 0x001B, (tcon_ & 0x80) != 0, 4 },
        { 0x10, 0x0023, (scon_ & 0x03) != 0, 0 }
    };

    // Pass 1: High-priority interrupts (IP bit = 1)
    for (const auto& s : srcs) {
        if ((ie_ & s.ieMask) && (ip_ & s.ieMask) && s.pending) {
            if (s.clearKind == 1 && (tcon_ & 0x01)) tcon_ &= ~0x02;
            else if (s.clearKind == 2) tcon_ &= ~0x20;
            else if (s.clearKind == 3 && (tcon_ & 0x04)) tcon_ &= ~0x08;
            else if (s.clearKind == 4) tcon_ &= ~0x80;

            push8(uint8_t(pc_ & 0xFF));
            push8(uint8_t(pc_ >> 8));
            pc_ = s.vector;
            irqInService_ |= 0x02;
            tickPeripherals(2);
            return true;
        }
    }

    // Pass 2: Low-priority interrupts (only if no low-priority ISR active)
    if (irqInService_ & 0x01) return false;
    for (const auto& s : srcs) {
        if ((ie_ & s.ieMask) && !(ip_ & s.ieMask) && s.pending) {
            if (s.clearKind == 1 && (tcon_ & 0x01)) tcon_ &= ~0x02;
            else if (s.clearKind == 2) tcon_ &= ~0x20;
            else if (s.clearKind == 3 && (tcon_ & 0x04)) tcon_ &= ~0x08;
            else if (s.clearKind == 4) tcon_ &= ~0x80;

            push8(uint8_t(pc_ & 0xFF));
            push8(uint8_t(pc_ >> 8));
            pc_ = s.vector;
            irqInService_ |= 0x01;
            tickPeripherals(2);
            return true;
        }
    }
    return false;
}

int Cpu8051::step() {
    if (checkInterrupts()) {
        return 2;
    }

    uint8_t op = fetch8();
    int cycles = kCycles[op];

    auto relJump = [&](int8_t off) {
        pc_ = uint16_t(pc_ + off);
    };
    auto ajmpTarget = [&]() -> uint16_t {
        uint8_t lo = fetch8();
        return uint16_t((pc_ & 0xF800) | ((uint16_t(op) & 0xE0) << 3) | lo);
    };

    switch (op) {
        case 0x00: break; // NOP

        // AJMP
        case 0x01: case 0x21: case 0x41: case 0x61:
        case 0x81: case 0xA1: case 0xC1: case 0xE1:
            pc_ = ajmpTarget();
            break;

        // ACALL
        case 0x11: case 0x31: case 0x51: case 0x71:
        case 0x91: case 0xB1: case 0xD1: case 0xF1: {
            uint16_t dst = ajmpTarget();
            push8(uint8_t(pc_ & 0xFF));
            push8(uint8_t(pc_ >> 8));
            pc_ = dst;
            break;
        }

        case 0x02: pc_ = fetch16(); break; // LJMP
        case 0x12: { // LCALL
            uint16_t dst = fetch16();
            push8(uint8_t(pc_ & 0xFF));
            push8(uint8_t(pc_ >> 8));
            pc_ = dst;
            break;
        }
        case 0x22: { // RET
            uint8_t hi = pop8();
            uint8_t lo = pop8();
            pc_ = (uint16_t(hi) << 8) | lo;
            break;
        }
        case 0x32: { // RETI
            uint8_t hi = pop8();
            uint8_t lo = pop8();
            pc_ = (uint16_t(hi) << 8) | lo;
            if (irqInService_ & 0x02) irqInService_ &= ~0x02;
            else irqInService_ &= ~0x01;
            blockIrqOneInst_ = true;
            break;
        }

        // Rotates
        case 0x03: acc_ = uint8_t((acc_ >> 1) | (acc_ << 7)); break; // RR A
        case 0x13: { // RRC A
            bool c = (psw_ & 0x80) != 0;
            bool lsb = (acc_ & 0x01) != 0;
            acc_ = uint8_t((acc_ >> 1) | (c ? 0x80 : 0));
            if (lsb) psw_ |= 0x80; else psw_ &= ~0x80;
            break;
        }
        case 0x23: acc_ = uint8_t((acc_ << 1) | (acc_ >> 7)); break; // RL A
        case 0x33: { // RLC A
            bool c = (psw_ & 0x80) != 0;
            bool msb = (acc_ & 0x80) != 0;
            acc_ = uint8_t((acc_ << 1) | (c ? 0x01 : 0));
            if (msb) psw_ |= 0x80; else psw_ &= ~0x80;
            break;
        }

        // INC / DEC
        case 0x04: ++acc_; break;
        case 0x14: --acc_; break;
        case 0x05: { uint8_t d = fetch8(); writeDirect(d, uint8_t(readDirect(d, true) + 1)); break; }
        case 0x15: { uint8_t d = fetch8(); writeDirect(d, uint8_t(readDirect(d, true) - 1)); break; }
        case 0x06: case 0x07: { uint8_t a = regRef(op & 1); writeIndirect(a, uint8_t(readIndirect(a) + 1)); break; }
        case 0x16: case 0x17: { uint8_t a = regRef(op & 1); writeIndirect(a, uint8_t(readIndirect(a) - 1)); break; }
        case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F:
            ++regRef(op & 7); break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F:
            --regRef(op & 7); break;

        // Bit branches
        case 0x10: { // JBC bit, rel
            uint8_t b = fetch8();
            int8_t rel = int8_t(fetch8());
            if (readBit(b, true)) { writeBit(b, false); relJump(rel); }
            break;
        }
        case 0x20: { // JB bit, rel
            uint8_t b = fetch8();
            int8_t rel = int8_t(fetch8());
            if (readBit(b, false)) relJump(rel);
            break;
        }
        case 0x30: { // JNB bit, rel
            uint8_t b = fetch8();
            int8_t rel = int8_t(fetch8());
            if (!readBit(b, false)) relJump(rel);
            break;
        }

        // Conditional jumps & SJMP
        case 0x40: { int8_t r = int8_t(fetch8()); if (psw_ & 0x80) relJump(r); break; } // JC
        case 0x50: { int8_t r = int8_t(fetch8()); if (!(psw_ & 0x80)) relJump(r); break; } // JNC
        case 0x60: { int8_t r = int8_t(fetch8()); if (acc_ == 0) relJump(r); break; } // JZ
        case 0x70: { int8_t r = int8_t(fetch8()); if (acc_ != 0) relJump(r); break; } // JNZ
        case 0x80: { int8_t r = int8_t(fetch8()); relJump(r); break; } // SJMP
        case 0x73: pc_ = uint16_t(((uint16_t(dph_) << 8) | dpl_) + acc_); break; // JMP @A+DPTR

        // ADD
        case 0x24: doAdd(fetch8(), false); break;
        case 0x25: doAdd(readDirect(fetch8()), false); break;
        case 0x26: case 0x27: doAdd(readIndirect(regRef(op & 1)), false); break;
        case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F:
            doAdd(regRef(op & 7), false); break;

        // ADDC
        case 0x34: doAdd(fetch8(), true); break;
        case 0x35: doAdd(readDirect(fetch8()), true); break;
        case 0x36: case 0x37: doAdd(readIndirect(regRef(op & 1)), true); break;
        case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
            doAdd(regRef(op & 7), true); break;

        // ORL
        case 0x42: { uint8_t d = fetch8(); writeDirect(d, readDirect(d, true) | acc_); break; }
        case 0x43: { uint8_t d = fetch8(); uint8_t v = fetch8(); writeDirect(d, readDirect(d, true) | v); break; }
        case 0x44: acc_ |= fetch8(); break;
        case 0x45: acc_ |= readDirect(fetch8()); break;
        case 0x46: case 0x47: acc_ |= readIndirect(regRef(op & 1)); break;
        case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
            acc_ |= regRef(op & 7); break;

        // ANL
        case 0x52: { uint8_t d = fetch8(); writeDirect(d, readDirect(d, true) & acc_); break; }
        case 0x53: { uint8_t d = fetch8(); uint8_t v = fetch8(); writeDirect(d, readDirect(d, true) & v); break; }
        case 0x54: acc_ &= fetch8(); break;
        case 0x55: acc_ &= readDirect(fetch8()); break;
        case 0x56: case 0x57: acc_ &= readIndirect(regRef(op & 1)); break;
        case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
            acc_ &= regRef(op & 7); break;

        // XRL
        case 0x62: { uint8_t d = fetch8(); writeDirect(d, readDirect(d, true) ^ acc_); break; }
        case 0x63: { uint8_t d = fetch8(); uint8_t v = fetch8(); writeDirect(d, readDirect(d, true) ^ v); break; }
        case 0x64: acc_ ^= fetch8(); break;
        case 0x65: acc_ ^= readDirect(fetch8()); break;
        case 0x66: case 0x67: acc_ ^= readIndirect(regRef(op & 1)); break;
        case 0x68: case 0x69: case 0x6A: case 0x6B: case 0x6C: case 0x6D: case 0x6E: case 0x6F:
            acc_ ^= regRef(op & 7); break;

        // SUBB
        case 0x94: doSubb(fetch8()); break;
        case 0x95: doSubb(readDirect(fetch8())); break;
        case 0x96: case 0x97: doSubb(readIndirect(regRef(op & 1))); break;
        case 0x98: case 0x99: case 0x9A: case 0x9B: case 0x9C: case 0x9D: case 0x9E: case 0x9F:
            doSubb(regRef(op & 7)); break;

        // Bit ALU
        case 0x72: if (readBit(fetch8())) psw_ |= 0x80; break; // ORL C, bit
        case 0xA0: if (!readBit(fetch8())) psw_ |= 0x80; break; // ORL C, /bit
        case 0x82: if (!readBit(fetch8())) psw_ &= ~0x80; break; // ANL C, bit
        case 0xB0: if (readBit(fetch8())) psw_ &= ~0x80; break; // ANL C, /bit
        case 0x92: writeBit(fetch8(), (psw_ & 0x80) != 0); break; // MOV bit, C
        case 0xA2: if (readBit(fetch8())) psw_ |= 0x80; else psw_ &= ~0x80; break; // MOV C, bit
        case 0xC2: writeBit(fetch8(), false); break; // CLR bit
        case 0xC3: psw_ &= ~0x80; break; // CLR C
        case 0xD2: writeBit(fetch8(), true); break; // SETB bit
        case 0xD3: psw_ |= 0x80; break; // SETB C
        case 0xB2: { uint8_t b = fetch8(); writeBit(b, !readBit(b, true)); break; } // CPL bit
        case 0xB3: psw_ ^= 0x80; break; // CPL C

        // MOV immediate
        case 0x74: acc_ = fetch8(); break;
        case 0x75: { uint8_t d = fetch8(); uint8_t v = fetch8(); writeDirect(d, v); break; }
        case 0x76: case 0x77: writeIndirect(regRef(op & 1), fetch8()); break;
        case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
            regRef(op & 7) = fetch8(); break;

        // MOV direct, ...
        case 0x85: { uint8_t src = fetch8(); uint8_t dst = fetch8(); writeDirect(dst, readDirect(src)); break; }
        case 0x86: case 0x87: { uint8_t d = fetch8(); writeDirect(d, readIndirect(regRef(op & 1))); break; }
        case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8C: case 0x8D: case 0x8E: case 0x8F:
            writeDirect(fetch8(), regRef(op & 7)); break;

        // MOV ..., direct
        case 0xA6: case 0xA7: writeIndirect(regRef(op & 1), readDirect(fetch8())); break;
        case 0xA8: case 0xA9: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
            regRef(op & 7) = readDirect(fetch8()); break;

        // MOV A, ... / MOV ..., A
        case 0xE5: acc_ = readDirect(fetch8()); break;
        case 0xE6: case 0xE7: acc_ = readIndirect(regRef(op & 1)); break;
        case 0xE8: case 0xE9: case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF:
            acc_ = regRef(op & 7); break;
        case 0xF5: writeDirect(fetch8(), acc_); break;
        case 0xF6: case 0xF7: writeIndirect(regRef(op & 1), acc_); break;
        case 0xF8: case 0xF9: case 0xFA: case 0xFB: case 0xFC: case 0xFD: case 0xFE: case 0xFF:
            regRef(op & 7) = acc_; break;

        // MOV DPTR / INC DPTR
        case 0x90: dph_ = fetch8(); dpl_ = fetch8(); break;
        case 0xA3: if (++dpl_ == 0) ++dph_; break;

        // MOVC
        case 0x83: acc_ = fetchCode(uint16_t(pc_ + acc_)); break;
        case 0x93: acc_ = fetchCode(uint16_t(((uint16_t(dph_) << 8) | dpl_) + acc_)); break;

        // MOVX
        case 0xE0: acc_ = readXram((uint16_t(dph_) << 8) | dpl_); break;
        case 0xF0: writeXram((uint16_t(dph_) << 8) | dpl_, acc_); break;
        case 0xE2: case 0xE3: acc_ = readXram((uint16_t(portLatch_[2]) << 8) | regRef(op & 1)); break;
        case 0xF2: case 0xF3: writeXram((uint16_t(portLatch_[2]) << 8) | regRef(op & 1), acc_); break;

        // MUL / DIV / DA / SWAP / CLR A / CPL A
        case 0xA4: { // MUL AB
            uint16_t prod = uint16_t(acc_) * uint16_t(b_);
            acc_ = uint8_t(prod & 0xFF);
            b_ = uint8_t(prod >> 8);
            psw_ &= ~0x84; // CY=0, OV=0
            if (b_ != 0) psw_ |= 0x04;
            break;
        }
        case 0x84: { // DIV AB
            psw_ &= ~0x84;
            if (b_ == 0) {
                psw_ |= 0x04;
            } else {
                uint8_t q = acc_ / b_;
                uint8_t r = acc_ % b_;
                acc_ = q;
                b_ = r;
            }
            break;
        }
        case 0xD4: doDa(); break;
        case 0xC4: acc_ = uint8_t((acc_ << 4) | (acc_ >> 4)); break;
        case 0xE4: acc_ = 0; break;
        case 0xF4: acc_ = uint8_t(~acc_); break;

        // PUSH / POP
        case 0xC0: push8(readDirect(fetch8())); break;
        case 0xD0: { uint8_t d = fetch8(); writeDirect(d, pop8()); break; }

        // XCH / XCHD
        case 0xC5: {
            uint8_t d = fetch8();
            uint8_t v = readDirect(d, true);
            writeDirect(d, acc_);
            acc_ = v;
            break;
        }
        case 0xC6: case 0xC7: {
            uint8_t a = regRef(op & 1);
            uint8_t v = readIndirect(a);
            writeIndirect(a, acc_);
            acc_ = v;
            break;
        }
        case 0xC8: case 0xC9: case 0xCA: case 0xCB: case 0xCC: case 0xCD: case 0xCE: case 0xCF: {
            uint8_t& r = regRef(op & 7);
            std::swap(acc_, r);
            break;
        }
        case 0xD6: case 0xD7: { // XCHD A, @Ri
            uint8_t a = regRef(op & 1);
            uint8_t v = readIndirect(a);
            writeIndirect(a, uint8_t((v & 0xF0) | (acc_ & 0x0F)));
            acc_ = uint8_t((acc_ & 0xF0) | (v & 0x0F));
            break;
        }

        // CJNE
        case 0xB4: { // CJNE A, #imm, rel
            uint8_t imm = fetch8();
            int8_t rel = int8_t(fetch8());
            if (acc_ < imm) psw_ |= 0x80; else psw_ &= ~0x80;
            if (acc_ != imm) relJump(rel);
            break;
        }
        case 0xB5: { // CJNE A, dir, rel
            uint8_t v = readDirect(fetch8());
            int8_t rel = int8_t(fetch8());
            if (acc_ < v) psw_ |= 0x80; else psw_ &= ~0x80;
            if (acc_ != v) relJump(rel);
            break;
        }
        case 0xB6: case 0xB7: { // CJNE @Ri, #imm, rel
            uint8_t v = readIndirect(regRef(op & 1));
            uint8_t imm = fetch8();
            int8_t rel = int8_t(fetch8());
            if (v < imm) psw_ |= 0x80; else psw_ &= ~0x80;
            if (v != imm) relJump(rel);
            break;
        }
        case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF: {
            uint8_t v = regRef(op & 7);
            uint8_t imm = fetch8();
            int8_t rel = int8_t(fetch8());
            if (v < imm) psw_ |= 0x80; else psw_ &= ~0x80;
            if (v != imm) relJump(rel);
            break;
        }

        // DJNZ
        case 0xD5: { // DJNZ dir, rel
            uint8_t d = fetch8();
            int8_t rel = int8_t(fetch8());
            uint8_t v = uint8_t(readDirect(d, true) - 1);
            writeDirect(d, v);
            if (v != 0) relJump(rel);
            break;
        }
        case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
            int8_t rel = int8_t(fetch8());
            uint8_t& r = regRef(op & 7);
            if (--r != 0) relJump(rel);
            break;
        }

        case 0xA5: break; // Reserved / NOP on 8051
    }

    tickPeripherals(cycles);
    return cycles;
}

int Cpu8051::runCycles(int cycles) {
    int done = 0;
    while (done < cycles) {
        done += step();
    }
    return done;
}

} // namespace sx240
