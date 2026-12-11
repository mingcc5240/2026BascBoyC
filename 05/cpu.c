#include "cpu.h"
#include "mem.h"

/* 전역 레지스터 정의 */
uint8_t  a = 0, b = 0, c = 0, d = 0, e = 0, h = 0, l = 0, f = 0;
uint16_t pc = 0x0100;
uint16_t sp = 0xFFFE;

bool     IME = true;
int      ime_stat = 0;
int32_t  Clcount = 0;
int32_t  Mhz = 0;

bool     bCpuRun = false;
bool     utu = true;
int      smp = 0;
int      cpuS = 0;

int32_t  tvm = 1024;
int32_t  m_DividerVariable = 0;
int32_t  m_CurrentClockSpeed = 1024;
int32_t  m_TimerVariable = 0;

/* 명령어별 T-Cycle(클록) 테이블 (기본 256개 Opcode) */
static int cpc[256];

/* =========================================================================
 * 플래그 레지스터(F) 헬퍼 함수 (Bit 7: Z, Bit 6: N, Bit 5: H, Bit 4: C)
 * ========================================================================= */
static inline void setZ(bool val) { if (val) f |= 0x80; else f &= 0x7F; }
static inline void setN(bool val) { if (val) f |= 0x40; else f &= 0xBF; }
static inline void setH(bool val) { if (val) f |= 0x20; else f &= 0xDF; }
static inline void setC(bool val) { if (val) f |= 0x10; else f &= 0xEF; }

static inline bool getZ(void) { return (f & 0x80) != 0; }
static inline bool getN(void) { return (f & 0x40) != 0; }
static inline bool getH(void) { return (f & 0x20) != 0; }
static inline bool getC(void) { return (f & 0x10) != 0; }

/* =========================================================================
 * ALU 산술 / 논리 / 비트 회전 연산 서브루틴 (Blargg 테스트 검증 로직)
 * ========================================================================= */
static void op_rl(uint8_t* reg8) {
    bool newC = (*reg8 & 0x80) != 0;
    *reg8 = (uint8_t)(((*reg8 << 1) | (getC() ? 1 : 0)) & 0xFF);
    setZ(*reg8 == 0);
    setH(false);
    setN(false);
    setC(newC);
}

static void op_rla(void) {
    uint8_t oldC = getC() ? 1 : 0;
    uint8_t newC = (a >> 7) & 1;
    a = (uint8_t)(((a << 1) | oldC) & 0xFF);
    setC(newC == 1);
    setZ(false); /* RLA는 결과가 0이어도 Z 플래그를 무조건 클리어 */
    setN(false);
    setH(false);
}

static void op_rlc(uint8_t* reg8) {
    bool newC = (*reg8 & 0x80) != 0;
    *reg8 = (uint8_t)(((*reg8 << 1) | (newC ? 1 : 0)) & 0xFF);
    setC(newC);
    setZ(*reg8 == 0);
    setH(false);
    setN(false);
}

static void op_rlca(void) {
    uint8_t bit7 = (a >> 7) & 1;
    a = (uint8_t)(((a << 1) | bit7) & 0xFF);
    setC(bit7 == 1);
    setZ(false);
    setN(false);
    setH(false);
}

static void op_rr(uint8_t* reg8) {
    bool newC = (*reg8 & 0x01) != 0;
    *reg8 = (uint8_t)((*reg8 >> 1) | (getC() ? 0x80 : 0x00));
    setZ(*reg8 == 0);
    setH(false);
    setN(false);
    setC(newC);
}

static void op_rra(void) {
    uint8_t oldC = getC() ? 1 : 0;
    uint8_t newC = a & 1;
    a = (uint8_t)((a >> 1) | (oldC << 7));
    setC(newC == 1);
    setZ(false);
    setN(false);
    setH(false);
}

static void op_rrc(uint8_t* reg8) {
    bool newC = (*reg8 & 0x01) != 0;
    *reg8 = (uint8_t)((*reg8 >> 1) | (newC ? 0x80 : 0x00));
    setC(newC);
    setZ(*reg8 == 0);
    setH(false);
    setN(false);
}

static void op_rrca(void) {
    uint8_t bit0 = a & 1;
    a = (uint8_t)((a >> 1) | (bit0 << 7));
    setC(bit0 == 1);
    setZ(false);
    setN(false);
    setH(false);
}

static void op_sla(uint8_t* reg8) {
    setC((*reg8 & 0x80) != 0);
    *reg8 = (uint8_t)((*reg8 << 1) & 0xFF);
    setZ(*reg8 == 0);
    setH(false);
    setN(false);
}

static void op_sra(uint8_t* reg8) {
    setC((*reg8 & 0x01) != 0);
    *reg8 = (uint8_t)((*reg8 >> 1) | (*reg8 & 0x80));
    setZ(*reg8 == 0);
    setH(false);
    setN(false);
}

static void op_srl(uint8_t* reg8) {
    setC((*reg8 & 0x01) != 0);
    *reg8 = (uint8_t)(*reg8 >> 1);
    setZ(*reg8 == 0);
    setH(false);
    setN(false);
}

static void op_swap(uint8_t* reg8) {
    *reg8 = (uint8_t)((*reg8 >> 4) | ((*reg8 & 0x0F) << 4));
    setZ(*reg8 == 0);
    setN(false);
    setH(false);
    setC(false);
}

static void op_add(uint8_t val) {
    uint16_t sum = (uint16_t)a + val;
    setZ((sum & 0xFF) == 0);
    setC(sum > 0xFF);
    setH(((a & 0x0F) + (val & 0x0F)) > 0x0F);
    setN(false);
    a = (uint8_t)(sum & 0xFF);
}

static void op_adc(uint8_t val) {
    uint8_t carry = getC() ? 1 : 0;
    uint16_t sum = (uint16_t)a + val + carry;
    setZ((sum & 0xFF) == 0);
    setC(sum > 0xFF);
    setH(((a & 0x0F) + (val & 0x0F) + carry) > 0x0F);
    setN(false);
    a = (uint8_t)(sum & 0xFF);
}

static void op_sub(uint8_t val) {
    setZ(a == val);
    setC(a < val);
    setH((a & 0x0F) < (val & 0x0F));
    setN(true);
    a = (uint8_t)((a - val) & 0xFF);
}

static void op_sbc(uint8_t val) {
    uint8_t carry = getC() ? 1 : 0;
    int totalSub = (int)val + carry;
    setH((a & 0x0F) < ((val & 0x0F) + carry));
    setC((int)a < totalSub);
    setN(true);
    a = (uint8_t)((a - totalSub) & 0xFF);
    setZ(a == 0);
}

static void op_and(uint8_t val) {
    a &= val;
    setZ(a == 0);
    setN(false);
    setC(false);
    setH(true);
}

static void op_or(uint8_t val) {
    a |= val;
    setZ(a == 0);
    setN(false);
    setH(false);
    setC(false);
}

static void op_xor(uint8_t val) {
    a ^= val;
    setZ(a == 0);
    setN(false);
    setH(false);
    setC(false);
}

static void op_cp(uint8_t val) {
    setC(a < val);
    setH((a & 0x0F) < (val & 0x0F));
    setZ(a == val);
    setN(true);
}

static void op_inc(uint8_t* reg8) {
    *reg8 = (uint8_t)((*reg8 + 1) & 0xFF);
    setH((*reg8 & 0x0F) == 0);
    setZ(*reg8 == 0);
    setN(false);
}

static void op_dec(uint8_t* reg8) {
    uint8_t orig = *reg8;
    setH((orig & 0x0F) == 0);
    setN(true);
    *reg8 = (uint8_t)((orig - 1) & 0xFF);
    setZ(*reg8 == 0);
}

static void op_inc16(uint8_t* hi, uint8_t* lo) {
    uint16_t val = (uint16_t)(((*hi << 8) | *lo) + 1);
    *hi = (uint8_t)(val >> 8);
    *lo = (uint8_t)(val & 0xFF);
}

static void op_dec16(uint8_t* hi, uint8_t* lo) {
    uint16_t val = (uint16_t)(((*hi << 8) | *lo) - 1);
    *hi = (uint8_t)(val >> 8);
    *lo = (uint8_t)(val & 0xFF);
}

static void op_addHL(uint8_t r1h, uint8_t r1l) {
    uint32_t hlVal = ((uint32_t)h << 8) | l;
    uint32_t r1Val = ((uint32_t)r1h << 8) | r1l;
    setH(((hlVal & 0x0FFF) + (r1Val & 0x0FFF)) > 0x0FFF);
    setC((hlVal + r1Val) > 0xFFFF);
    setN(false);
    uint16_t sum = (uint16_t)((hlVal + r1Val) & 0xFFFF);
    h = (uint8_t)(sum >> 8);
    l = (uint8_t)(sum & 0xFF);
}

static void op_addSP(uint8_t rawByte) {
    uint8_t spLow = (uint8_t)(sp & 0xFF);
    setH(((spLow & 0x0F) + (rawByte & 0x0F)) > 0x0F);
    setC(((int)spLow + rawByte) > 0xFF);
    int8_t offset = (int8_t)rawByte;
    sp = (uint16_t)(sp + offset);
    setZ(false);
    setN(false);
}

static void op_daa(void) {
    uint8_t u = 0;
    bool setCarry = false;

    if (!getN()) {
        if (getH() || ((a & 0x0F) > 9)) u |= 0x06;
        if (getC() || (a > 0x99)) {
            u |= 0x60;
            setCarry = true;
        }
        a = (uint8_t)((a + u) & 0xFF);
    }
    else {
        if (getH()) u |= 0x06;
        if (getC()) u |= 0x60;
        a = (uint8_t)((a - u) & 0xFF);
    }

    if (setCarry) setC(true);
    setH(false);
    setZ(a == 0);
}

static inline void op_push(uint8_t reg8) {
    sp--;
    WriteM(sp, reg8);
}

static inline void op_pop(uint8_t* reg8) {
    *reg8 = readM(sp);
    sp++;
}

static inline void op_bit(uint8_t reg8, uint8_t bit_num) {
    setZ((reg8 & (1U << bit_num)) == 0);
    setN(false);
    setH(true);
}

static inline void op_set(uint8_t* reg8, uint8_t bit_num) {
    *reg8 |= (uint8_t)(1U << bit_num);
}

static inline void op_res(uint8_t* reg8, uint8_t bit_num) {
    *reg8 &= (uint8_t)(~(1U << bit_num));
}

static inline void op_jp(uint16_t addr, bool cc) {
    if (cc) pc = addr;
}

static inline void op_jr(uint8_t rawOffset, bool cc) {
    int8_t offset = (int8_t)rawOffset;
    if (cc) pc = (uint16_t)(pc + offset);
}

static inline void op_call(uint16_t addr, bool cc) {
    if (cc) {
        op_push((uint8_t)(pc >> 8));
        op_push((uint8_t)(pc & 0xFF));
        pc = addr;
    }
}

static inline void op_rst(uint16_t vec) {
    op_push((uint8_t)(pc >> 8));
    op_push((uint8_t)(pc & 0xFF));
    pc = vec;
}

static inline void op_ret(bool cc) {
    if (cc) {
        uint8_t lo = readM(sp++);
        uint8_t hi = readM(sp++);
        pc = (uint16_t)((hi << 8) | lo);
    }
}

static inline void op_reti(void) {
    uint8_t lo = readM(sp++);
    uint8_t hi = readM(sp++);
    pc = (uint16_t)((hi << 8) | lo);
    IME = true;
}

static void op_halt(void) {
    uint8_t ieReg = RAM[0][0xFFFF];
    uint8_t ifReg = RAM[0][0xFF0F];
    uint8_t pending = ieReg & ifReg & 0x1F;

    /* 대기 중인 인터럽트가 없으면 PC를 제자리에 동결 */
    if (pending == 0) {
        pc--;
        return;
    }

    /* IME가 꺼져 있으면 ISR 점프 없이 HALT만 해제 */
    if (!IME) return;

    /* IME가 켜져 있으면 현재 PC를 스택에 저장하고 인터럽트 벡터로 점프 */
    IME = false;
    op_push((uint8_t)(pc >> 8));
    op_push((uint8_t)(pc & 0xFF));

    if (pending & 0x01) { pc = 0x0040; RAM[0][0xFF0F] &= ~0x01; } /* V-Blank */
    else if (pending & 0x02) { pc = 0x0048; RAM[0][0xFF0F] &= ~0x02; } /* LCD STAT */
    else if (pending & 0x04) { pc = 0x0050; RAM[0][0xFF0F] &= ~0x04; } /* Timer */
    else if (pending & 0x08) { pc = 0x0058; RAM[0][0xFF0F] &= ~0x08; } /* Serial */
    else if (pending & 0x10) { pc = 0x0060; RAM[0][0xFF0F] &= ~0x10; } /* Joypad */
}

/* =========================================================================
 * CPU 초기화 및 리셋
 * ========================================================================= */
void InitCPU(void) {
    static const uint8_t m_cycles[256] = {
        1,3,2,2,1,1,2,1,5,2,2,2,1,1,2,1,
        1,3,2,2,1,1,2,1,2,2,2,2,1,1,2,1,
        2,3,2,2,1,1,2,1,2,2,2,2,1,1,2,1,
        2,3,2,2,3,3,3,1,2,2,2,2,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        2,2,2,2,2,2,1,2,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        2,3,3,4,3,4,2,4,2,4,3,2,3,6,2,4,
        2,3,3,3,3,4,2,4,2,4,3,0,3,0,2,4,
        3,3,2,0,0,4,2,4,4,1,4,0,0,0,2,4,
        2,3,2,1,0,4,2,4,2,2,4,1,0,0,2,4
    };
    for (int i = 0; i < 256; i++) {
        cpc[i] = m_cycles[i] * 4;
    }
}
void reset(void) {
    smp = 0;
    cpuS = 0;
    IME = true;
    ime_stat = 0;
    Clcount = 0;
    /* 부트 ROM 직후 하드웨어 초기 레지스터 값 */
    a = (GBM == 0) ? 0x01 : 0x11;
    f = 0xB0;
    b = 0x00; c = 0x13;
    d = 0x00; e = 0xD8;
    h = 0x01; l = 0x4D;
    pc = 0x0100;
    sp = 0xFFFE;
    WriteM(0xFF05, 0x00); /* TIMA */
    WriteM(0xFF06, 0x00); /* TMA */
    WriteM(0xFF07, 0x00); /* TAC */
    WriteM(0xFF10, 0x80); /* NR10 */
    WriteM(0xFF11, 0xBF); /* NR11 */
    WriteM(0xFF12, 0xF3); /* NR12 */
    WriteM(0xFF14, 0xBF); /* NR14 */
    WriteM(0xFF16, 0x3F); /* NR21 */
    WriteM(0xFF17, 0x00); /* NR22 */
    WriteM(0xFF19, 0xBF); /* NR24 */
    WriteM(0xFF1A, 0x7F); /* NR30 */
    WriteM(0xFF1B, 0xFF); /* NR31 */
    WriteM(0xFF1C, 0x9F); /* NR32 */
    WriteM(0xFF1E, 0xBF); /* NR33 */
    WriteM(0xFF20, 0xFF); /* NR41 */
    WriteM(0xFF21, 0x00); /* NR42 */
    WriteM(0xFF22, 0x00); /* NR43 */
    WriteM(0xFF23, 0xBF); /* NR44 */
    WriteM(0xFF24, 0x77); /* NR50 */
    WriteM(0xFF25, 0xF3); /* NR51 */
    WriteM(0xFF26, 0xF1); /* NR52 */
    WriteM(0xFF40, 0x91); /* LCDC */
    WriteM(0xFF42, 0x00); /* SCY */
    WriteM(0xFF43, 0x00); /* SCX */
    WriteM(0xFF45, 0x00); /* LYC */
    WriteM(0xFF47, 0xE4); /* BGP */
    WriteM(0xFF48, 0xE4); /* OBP0 */
    WriteM(0xFF49, 0xE4); /* OBP1 */
    WriteM(0xFF4A, 0x00); /* WY */
    WriteM(0xFF4B, 0x00); /* WX */
    WriteM(0xFFFF, 0x00); /* IE */
    utu = true;
}
/* =========================================================================
• 하드웨어 인터럽트 요청 처리 (IntReq) 및 타이머 (utimer)
• ========================================================================= */
void IntReq(void) {
    if (!IME) return;uint8_t triggered = RAM[0][0xFFFF] & RAM[0][0xFF0F] & 0x1F;
    if (triggered == 0) return;/* 현재 PC를 스택에 백업하고 IME 비활성화 */
    op_push((uint8_t)(pc >> 8));
    op_push((uint8_t)(pc & 0xFF));
    IME = false;if (triggered & 0x01) { pc = 0x0040; RAM[0][0xFF0F] &= ~0x01; } /* V-Blank */
    else if (triggered & 0x02) { pc = 0x0048; RAM[0][0xFF0F] &= ~0x02; } /* LCDC STAT */
    else if (triggered & 0x04) { pc = 0x0050; RAM[0][0xFF0F] &= ~0x04; } /* Timer */
    else if (triggered & 0x08) { pc = 0x0058; RAM[0][0xFF0F] &= ~0x08; } /* Serial */
    else if (triggered & 0x10) { pc = 0x0060; RAM[0][0xFF0F] &= ~0x10; } /* Joypad */
}
void SetTimerClock(uint8_t tac_val) {
    switch (tac_val & 0x03) {
    case 0: tvm = 1024;  break;
    case 1: tvm = 65536; break;
    case 2: tvm = 16384; break;
    case 3: tvm = 4096;  break;
    }
}
void utimer(int cycles) {
    /* 1. DIV 레지스터 (0xFF04): 256클록마다 1 증가 */
    m_DividerVariable += cycles;
    if (m_DividerVariable >= 256) {
        m_DividerVariable -= 256;
        RAM[0][0xFF04] = (uint8_t)((RAM[0][0xFF04] + 1) & 0xFF);
    }
    /* 2. TAC (0xFF07) Bit 2 활성화 시 TIMA (0xFF05) 증가 */
    uint8_t timerAtts = readM(0xFF07);
    if (timerAtts & 0x04) {
    switch (timerAtts & 0x03) {
    case 0: m_CurrentClockSpeed = 1024; break; /* 4096 Hz */
    case 1: m_CurrentClockSpeed = 16;   break; /* 262144 Hz */
    case 2: m_CurrentClockSpeed = 64;   break; /* 65536 Hz */
    case 3: m_CurrentClockSpeed = 256;  break; /* 16384 Hz */
}
m_TimerVariable += cycles;
while (m_TimerVariable >= m_CurrentClockSpeed) {
    m_TimerVariable -= m_CurrentClockSpeed;
    uint8_t tima = readM(0xFF05);
    if (tima == 0xFF) {
        WriteM(0xFF05, readM(0xFF06));           /* TMA 값으로 리로드 */
        WriteM(0xFF0F, readM(0xFF0F) | 0x04);    /* Timer 인터럽트 요청 */
    }
    else {
        WriteM(0xFF05, (uint8_t)(tima + 1));
    }
}
}
}
/* =========================================================================
• 0xCB 확장 비트 연산 명령어 테이블 (256개)
• ========================================================================= */
static void ExecuteCB(uint8_t cb_op) {
    uint16_t hl = (uint16_t)((h << 8) | l);
    uint8_t  tmp;switch (cb_op) {
        /* RLC */
    case 0x00: op_rlc(&b); break; case 0x01: op_rlc(&c); break;
    case 0x02: op_rlc(&d); break; case 0x03: op_rlc(&e); break;
    case 0x04: op_rlc(&h); break; case 0x05: op_rlc(&l); break;
    case 0x06: tmp = readM(hl); op_rlc(&tmp); WriteM(hl, tmp); break;
    case 0x07: op_rlc(&a); break;/* RRC */
    case 0x08: op_rrc(&b); break; case 0x09: op_rrc(&c); break;
    case 0x0A: op_rrc(&d); break; case 0x0B: op_rrc(&e); break;
    case 0x0C: op_rrc(&h); break; case 0x0D: op_rrc(&l); break;
    case 0x0E: tmp = readM(hl); op_rrc(&tmp); WriteM(hl, tmp); break;
    case 0x0F: op_rrc(&a); break;/* RL */
    case 0x10: op_rl(&b); break; case 0x11: op_rl(&c); break;
    case 0x12: op_rl(&d); break; case 0x13: op_rl(&e); break;
    case 0x14: op_rl(&h); break; case 0x15: op_rl(&l); break;
    case 0x16: tmp = readM(hl); op_rl(&tmp); WriteM(hl, tmp); break;
    case 0x17: op_rl(&a); break;/* RR */
    case 0x18: op_rr(&b); break; case 0x19: op_rr(&c); break;
    case 0x1A: op_rr(&d); break; case 0x1B: op_rr(&e); break;
    case 0x1C: op_rr(&h); break; case 0x1D: op_rr(&l); break;
    case 0x1E: tmp = readM(hl); op_rr(&tmp); WriteM(hl, tmp); break;
    case 0x1F: op_rr(&a); break;/* SLA */
    case 0x20: op_sla(&b); break; case 0x21: op_sla(&c); break;
    case 0x22: op_sla(&d); break; case 0x23: op_sla(&e); break;
    case 0x24: op_sla(&h); break; case 0x25: op_sla(&l); break;
    case 0x26: tmp = readM(hl); op_sla(&tmp); WriteM(hl, tmp); break;
    case 0x27: op_sla(&a); break;/* SRA */
    case 0x28: op_sra(&b); break; case 0x29: op_sra(&c); break;
    case 0x2A: op_sra(&d); break; case 0x2B: op_sra(&e); break;
    case 0x2C: op_sra(&h); break; case 0x2D: op_sra(&l); break;
    case 0x2E: tmp = readM(hl); op_sra(&tmp); WriteM(hl, tmp); break;
    case 0x2F: op_sra(&a); break;/* SWAP */
    case 0x30: op_swap(&b); break; case 0x31: op_swap(&c); break;
    case 0x32: op_swap(&d); break; case 0x33: op_swap(&e); break;
    case 0x34: op_swap(&h); break; case 0x35: op_swap(&l); break;
    case 0x36: tmp = readM(hl); op_swap(&tmp); WriteM(hl, tmp); break;
    case 0x37: op_swap(&a); break;/* SRL */
    case 0x38: op_srl(&b); break; case 0x39: op_srl(&c); break;
    case 0x3A: op_srl(&d); break; case 0x3B: op_srl(&e); break;
    case 0x3C: op_srl(&h); break; case 0x3D: op_srl(&l); break;
    case 0x3E: tmp = readM(hl); op_srl(&tmp); WriteM(hl, tmp); break;
    case 0x3F: op_srl(&a); break;/* BIT n, r / RES n, r / SET n, r */
        /* BIT n, r / RES n, r / SET n, r */
    default: {
        uint8_t bit_idx = (cb_op >> 3) & 0x07;
        uint8_t reg_idx = cb_op & 0x07;
        uint8_t op_type = cb_op & 0xC0;

        if (reg_idx == 6) {
            /* 메모리 (HL) 대상 연산 */
            uint8_t val = readM(hl);
            if (op_type == 0x40) {
                op_bit(val, bit_idx);
            }
            else if (op_type == 0x80) {
                op_res(&val, bit_idx);
                WriteM(hl, val);
            }
            else if (op_type == 0xC0) {
                op_set(&val, bit_idx);
                WriteM(hl, val);
            }
        }
        else {
            /* 8비트 레지스터 대상 연산 */
            uint8_t* target = NULL;
            switch (reg_idx) {
            case 0: target = &b; break;
            case 1: target = &c; break;
            case 2: target = &d; break;
            case 3: target = &e; break;
            case 4: target = &h; break;
            case 5: target = &l; break;
            case 7: target = &a; break;
            }
            if (target != NULL) {
                if (op_type == 0x40)      op_bit(*target, bit_idx);
                else if (op_type == 0x80) op_res(target, bit_idx);
                else if (op_type == 0xC0) op_set(target, bit_idx);
            }
        }
        break;
    }

}
}
/* =========================================================================
• 메인 CPU 명령어 실행 사이클 (Fetch - Decode - Execute)
• ========================================================================= */
void RunCycles2(void) {
    uint8_t opcode = pb();
    Clcount += cpc[opcode];
    if (utu) utimer(cpc[opcode]);/* EI / DI 1명령어 지연 반영 */
    if (ime_stat == 3) { IME = true;  ime_stat = 0; }
    if (ime_stat == 4) { IME = false; ime_stat = 0; }
    if (ime_stat == 1) { ime_stat = 3; }
    if (ime_stat == 2) { ime_stat = 4; }uint16_t hl = (uint16_t)((h << 8) | l);
    uint16_t addr;
    uint8_t  tmp;switch (opcode) {
    case 0x00: break;                                       /* NOP */
    case 0x01: c = pb(); b = pb(); break;                   /* LD BC, nn */
    case 0x02: WriteM((uint16_t)((b << 8) | c), a); break;  /* LD (BC), A */
    case 0x03: op_inc16(&b, &c); break;                     /* INC BC */
    case 0x04: op_inc(&b); break;                           /* INC B */
    case 0x05: op_dec(&b); break;                           /* DEC B */
    case 0x06: b = pb(); break;                             /* LD B, n */
    case 0x07: op_rlca(); break;                            /* RLCA */
    case 0x08:                                              /* LD (nn), SP */
    addr = pw();
    WriteM(addr, (uint8_t)(sp & 0xFF));
    WriteM((uint16_t)(addr + 1), (uint8_t)(sp >> 8));
    break;
    case 0x09: op_addHL(b, c); break;                       /* ADD HL, BC */
    case 0x0A: a = readM((uint16_t)((b << 8) | c)); break;  /* LD A, (BC) */
    case 0x0B: op_dec16(&b, &c); break;                     /* DEC BC */
    case 0x0C: op_inc(&c); break;                           /* INC C */
    case 0x0D: op_dec(&c); break;                           /* DEC C */
    case 0x0E: c = pb(); break;                             /* LD C, n */
    case 0x0F: op_rrca(); break;                            /* RRCA */case 0x10:                                              /* STOP / GBC 배속 전환 */
    if (smp == 0) {
    if (joyval1 == 0 && joyval2 == 0) pc--;
    else pc++;
    } else {
    cpuS = (cpuS == 0) ? 1 : 0;
    RAM[0][0xFF4D] = (uint8_t)(cpuS * 128);
    smp = 0;
    }
    break;
    case 0x11: e = pb(); d = pb(); break;                   /* LD DE, nn */
    case 0x12: WriteM((uint16_t)((d << 8) | e), a); break;  /* LD (DE), A */
    case 0x13: op_inc16(&d, &e); break;                     /* INC DE */
    case 0x14: op_inc(&d); break;                           /* INC D */
    case 0x15: op_dec(&d); break;                           /* DEC D */
    case 0x16: d = pb(); break;                             /* LD D, n */
    case 0x17: op_rla(); break;                             /* RLA */
    case 0x18: op_jr(pb(), true); break;                    /* JR e */
    case 0x19: op_addHL(d, e); break;                       /* ADD HL, DE */
    case 0x1A: a = readM((uint16_t)((d << 8) | e)); break;  /* LD A, (DE) */
    case 0x1B: op_dec16(&d, &e); break;                     /* DEC DE */
    case 0x1C: op_inc(&e); break;                           /* INC E */
    case 0x1D: op_dec(&e); break;                           /* DEC E */
    case 0x1E: e = pb(); break;                             /* LD E, n */
    case 0x1F: op_rra(); break;                             /* RRA */
    case 0x20: op_jr(pb(), !getZ()); break;                 /* JR NZ, e */
    case 0x21: l = pb(); h = pb(); break;                   /* LD HL, nn */
    case 0x22: WriteM(hl, a); op_inc16(&h, &l); break;      /* LDI (HL), A */
    case 0x23: op_inc16(&h, &l); break;                     /* INC HL */
    case 0x24: op_inc(&h); break;                           /* INC H */
    case 0x25: op_dec(&h); break;                           /* DEC H */
    case 0x26: h = pb(); break;                             /* LD H, n */
    case 0x27: op_daa(); break;                             /* DAA */
    case 0x28: op_jr(pb(), getZ()); break;                  /* JR Z, e */
    case 0x29: op_addHL(h, l); break;                       /* ADD HL, HL */
    case 0x2A: a = readM(hl); op_inc16(&h, &l); break;      /* LDI A, (HL) */
    case 0x2B: op_dec16(&h, &l); break;                     /* DEC HL */
    case 0x2C: op_inc(&l); break;                           /* INC L */
    case 0x2D: op_dec(&l); break;                           /* DEC L */
    case 0x2E: l = pb(); break;                             /* LD L, n */
    case 0x2F: a = (uint8_t)(~a); setH(true); setN(true); break; /* CPL */
    case 0x30: op_jr(pb(), !getC()); break;                 /* JR NC, e */
    case 0x31: sp = pw(); break;                            /* LD SP, nn */
    case 0x32: WriteM(hl, a); op_dec16(&h, &l); break;      /* LDD (HL), A */
    case 0x33: sp++; break;                                 /* INC SP */
    case 0x34: tmp = readM(hl); op_inc(&tmp); WriteM(hl, tmp); break; /* INC (HL) */
    case 0x35: tmp = readM(hl); op_dec(&tmp); WriteM(hl, tmp); break; /* DEC (HL) */
    case 0x36: WriteM(hl, pb()); break;                     /* LD (HL), n */
    case 0x37: setC(true); setN(false); setH(false); break; /* SCF */
    case 0x38: op_jr(pb(), getC()); break;                  /* JR C, e */
    case 0x39: op_addHL((uint8_t)(sp >> 8), (uint8_t)(sp & 0xFF)); break; /* ADD HL, SP */
    case 0x3A: a = readM(hl); op_dec16(&h, &l); break;      /* LDD A, (HL) */
    case 0x3B: sp--; break;                                 /* DEC SP */
    case 0x3C: op_inc(&a); break;                           /* INC A */
    case 0x3D: op_dec(&a); break;                           /* DEC A */
    case 0x3E: a = pb(); break;                             /* LD A, n */
    case 0x3F: setC(!getC()); setN(false); setH(false); break; /* CCF  0x40 ~ 0x7F: 8비트 레지스터 간 LD 명령어 그룹 */
    case 0x40: break;             
    case 0x41: b = c; break;      case 0x42: b = d; break;      case 0x43: b = e; break;
    case 0x44: b = h; break;      case 0x45: b = l; break;
    case 0x46: b = readM(hl); break; case 0x47: b = a; break;case 0x48: c = b; break;      case 0x49: break;
    case 0x4A: c = d; break;      case 0x4B: c = e; break;
    case 0x4C: c = h; break;      case 0x4D: c = l; break;
    case 0x4E: c = readM(hl); break; case 0x4F: c = a; break;case 0x50: d = b; break;      case 0x51: d = c; break;
    case 0x52: break;             case 0x53: d = e; break;
    case 0x54: d = h; break;      case 0x55: d = l; break;
    case 0x56: d = readM(hl); break; case 0x57: d = a; break;case 0x58: e = b; break;      case 0x59: e = c; break;
    case 0x5A: e = d; break;      case 0x5B: break;
    case 0x5C: e = h; break;      case 0x5D: e = l; break;
    case 0x5E: e = readM(hl); break; case 0x5F: e = a; break;case 0x60: h = b; break;      case 0x61: h = c; break;
    case 0x62: h = d; break;      case 0x63: h = e; break;
    case 0x64: break;             case 0x65: h = l; break;
    case 0x66: h = readM(hl); break; case 0x67: h = a; break;case 0x68: l = b; break;      case 0x69: l = c; break;
    case 0x6A: l = d; break;      case 0x6B: l = e; break;
    case 0x6C: l = h; break;      case 0x6D: break;
    case 0x6E: l = readM(hl); break; case 0x6F: l = a; break;case 0x70: WriteM(hl, b); break; case 0x71: WriteM(hl, c); break;
    case 0x72: WriteM(hl, d); break; case 0x73: WriteM(hl, e); break;
    case 0x74: WriteM(hl, h); break; case 0x75: WriteM(hl, l); break;
    case 0x76: op_halt(); break;     case 0x77: WriteM(hl, a); break;case 0x78: a = b; break;      case 0x79: a = c; break;
    case 0x7A: a = d; break;      case 0x7B: a = e; break;
    case 0x7C: a = h; break;      case 0x7D: a = l; break;
    case 0x7E: a = readM(hl); break; case 0x7F: break;/* 0x80 ~ 0xBF: 8비트 산술/논리 연산 그룹 */
    case 0x80: op_add(b); break; case 0x81: op_add(c); break;
    case 0x82: op_add(d); break; case 0x83: op_add(e); break;
    case 0x84: op_add(h); break; case 0x85: op_add(l); break;
    case 0x86: op_add(readM(hl)); break; case 0x87: op_add(a); break;case 0x88: op_adc(b); break; case 0x89: op_adc(c); break;
    case 0x8A: op_adc(d); break; case 0x8B: op_adc(e); break;
    case 0x8C: op_adc(h); break; case 0x8D: op_adc(l); break;
    case 0x8E: op_adc(readM(hl)); break; case 0x8F: op_adc(a); break;case 0x90: op_sub(b); break; case 0x91: op_sub(c); break;
    case 0x92: op_sub(d); break; case 0x93: op_sub(e); break;
    case 0x94: op_sub(h); break; case 0x95: op_sub(l); break;
    case 0x96: op_sub(readM(hl)); break; case 0x97: op_sub(a); break;case 0x98: op_sbc(b); break; case 0x99: op_sbc(c); break;
    case 0x9A: op_sbc(d); break; case 0x9B: op_sbc(e); break;
    case 0x9C: op_sbc(h); break; case 0x9D: op_sbc(l); break;
    case 0x9E: op_sbc(readM(hl)); break; case 0x9F: op_sbc(a); break;case 0xA0: op_and(b); break; case 0xA1: op_and(c); break;
    case 0xA2: op_and(d); break; case 0xA3: op_and(e); break;
    case 0xA4: op_and(h); break; case 0xA5: op_and(l); break;
    case 0xA6: op_and(readM(hl)); break; case 0xA7: op_and(a); break;case 0xA8: op_xor(b); break; case 0xA9: op_xor(c); break;
    case 0xAA: op_xor(d); break; case 0xAB: op_xor(e); break;
    case 0xAC: op_xor(h); break; case 0xAD: op_xor(l); break;
    case 0xAE: op_xor(readM(hl)); break; case 0xAF: op_xor(a); break;case 0xB0: op_or(b); break;  case 0xB1: op_or(c); break;
    case 0xB2: op_or(d); break;  case 0xB3: op_or(e); break;
    case 0xB4: op_or(h); break;  case 0xB5: op_or(l); break;
    case 0xB6: op_or(readM(hl)); break; case 0xB7: op_or(a); break;
    case 0xB8: op_cp(b); break;  case 0xB9: op_cp(c); break;
    case 0xBA: op_cp(d); break;  case 0xBB: op_cp(e); break;
    case 0xBC: op_cp(h); break;  case 0xBD: op_cp(l); break;
    case 0xBE: op_cp(readM(hl)); break; case 0xBF: op_cp(a); break;
        /* 0xC0 ~ 0xFF: 분기, 스택, I/O 제어 명령어 그룹 */
    case 0xC0: op_ret(!getZ()); break;
    case 0xC1: op_pop(&c); op_pop(&b); break;
    case 0xC2: op_jp(pw(), !getZ()); break;
    case 0xC3: pc = pw(); break;
    case 0xC4: op_call(pw(), !getZ()); break;
    case 0xC5: op_push(b); op_push(c); break;
    case 0xC6: op_add(pb()); break;
    case 0xC7: op_rst(0x00); break;
    case 0xC8: op_ret(getZ()); break;
    case 0xC9: op_ret(true); break;
    case 0xCA: op_jp(pw(), getZ()); break;
    case 0xCB: ExecuteCB(pb()); break;
    case 0xCC: op_call(pw(), getZ()); break;
    case 0xCD: op_call(pw(), true); break;
    case 0xCE: op_adc(pb()); break;
    case 0xCF: op_rst(0x08); break;
    case 0xD0: op_ret(!getC()); break;
    case 0xD1: op_pop(&e); op_pop(&d); break;
    case 0xD2: op_jp(pw(), !getC()); break;
    case 0xD4: op_call(pw(), !getC()); break;
    case 0xD5: op_push(d); op_push(e); break;
    case 0xD6: op_sub(pb()); break;
    case 0xD7: op_rst(0x10); break;
    case 0xD8: op_ret(getC()); break;
    case 0xD9: op_reti(); break;
    case 0xDA: op_jp(pw(), getC()); break;
    case 0xDC: op_call(pw(), getC()); break;
    case 0xDE: op_sbc(pb()); break;
    case 0xDF: op_rst(0x18); break;
    case 0xE0: WriteM((uint16_t)(0xFF00 + pb()), a); break; /* LDH (n), A */
    case 0xE1: op_pop(&l); op_pop(&h); break;
    case 0xE2: WriteM((uint16_t)(0xFF00 + c), a); break;    /* LD (C), A */
    case 0xE5: op_push(h); op_push(l); break;
    case 0xE6: op_and(pb()); break;
    case 0xE7: op_rst(0x20); break;
    case 0xE8: op_addSP(pb()); break;
    case 0xE9: pc = hl; break;                              /* JP (HL) */
    case 0xEA: WriteM(pw(), a); break;                      /* LD (nn), A */
    case 0xEE: op_xor(pb()); break;
    case 0xEF: op_rst(0x28); break;
    case 0xF0: a = readM((uint16_t)(0xFF00 + pb())); break; /* LDH A, (n) */
    case 0xF1: op_pop(&f); op_pop(&a); f &= 0xF0; break;    /* POP AF (하위 4비트는 항상 0) */
    case 0xF2: a = readM((uint16_t)(0xFF00 + c)); break;    /* LD A, (C) */
    case 0xF3: ime_stat = 2; break;                         /* DI */
    case 0xF5: op_push(a); op_push(f); break;
    case 0xF6: op_or(pb()); break;
    case 0xF7: op_rst(0x30); break;
    case 0xF8: {                                            /* LD HL, SP+e8 */
    uint8_t rawByte = pb();
    uint8_t spLow = (uint8_t)(sp & 0xFF);
    setH(((spLow & 0x0F) + (rawByte & 0x0F)) > 0x0F);
    setC(((int)spLow + rawByte) > 0xFF);
    int8_t offset = (int8_t)rawByte;
    uint16_t res = (uint16_t)(sp + offset);
    h = (uint8_t)(res >> 8);
    l = (uint8_t)(res & 0xFF);
    setZ(false);
    setN(false);
    break;
    }
    case 0xF9: sp = hl; break;                              /* LD SP, HL */
    case 0xFA: a = readM(pw()); break;                      /* LD A, (nn) */
    case 0xFB: ime_stat = 1; break;                         /* EI */
    case 0xFE: op_cp(pb()); break;
    case 0xFF: op_rst(0x38); break;
    }
}