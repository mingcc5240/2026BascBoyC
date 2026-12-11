#define _CRT_SECURE_NO_WARNINGS
#include "mem.h"
#include <stdio.h>
#include <string.h>

/* 전역 변수 실체 정의 */
CartInfo rominfo;
uint8_t  ROM[129][16384];
uint8_t  RAM[8][65536];
uint8_t  bRam[16][8192];

int      GBM = 0;
bool     TGBC = true;

int      CurROMBank = 1;
int      CurRAMBank = 0;
int      vRamB = 0;
int      wRamB = 1;

uint8_t  joyval1 = 0;
uint8_t  joyval2 = 0;

uint16_t bgp[8][4];
uint16_t objp[8][4];
static int  bgpi = 0, objpi = 0;
static bool bgai = false, objai = false;

bool     Hdma = false;
int      hdmaS = 0, hdmaD = 0, Hdmal = 0;

static int  mbc1mode = 0;
static char sav_filename[512] = { 0 };

/* ROM/RAM 크기 코드 변환 테이블 */
static const int Rosn[256] = {
    [0] = 2,[1] = 4,[2] = 8,[3] = 16,[4] = 32,[5] = 64,[6] = 128,
    [52] = 72,[53] = 80,[54] = 96
};


static const int Rasn[256] = {
    [0] = 0,[1] = 1,[2] = 1,[3] = 4,[4] = 16
};

/* 카트리지 정보 및 메모리 초기화 */
void initCI(void) {
    memset(RAM, 0, sizeof(RAM));
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 4; j++) {
            bgp[i][j] = 0x7FFF;   /* 흰색(RGB555 최대값) 초기화 */
            objp[i][j] = 0x7FFF;
        }
    }

    CurROMBank = 1;
    CurRAMBank = 0;
    vRamB = 0;
    wRamB = 1;
    mbc1mode = 0;
    Hdma = false;

    /* 롬 헤더(0x0134 ~ 0x014F) 파싱 */
    memcpy(rominfo.nintendo_logo, &ROM[0][0x0104], 48);

    memset(rominfo.title, 0, sizeof(rominfo.title));
    for (int i = 0x0134; i <= 0x0142; i++) {
        uint8_t ch = ROM[0][i];
        if (ch == 0) break;
        rominfo.title[i - 0x0134] = (char)ch;
    }

    rominfo.gbc_flag = ROM[0][0x0143];
    rominfo.new_licensee[0] = ROM[0][0x0144];
    rominfo.new_licensee[1] = ROM[0][0x0145];
    rominfo.sgb_flag = ROM[0][0x0146];
    rominfo.cart_type = ROM[0][0x0147];
    rominfo.rom_size_code = ROM[0][0x0148];
    rominfo.ram_size_code = ROM[0][0x0149];
    rominfo.dest_code = ROM[0][0x014A];
    rominfo.old_licensee = ROM[0][0x014B];
    rominfo.mask_rom_ver = ROM[0][0x014C];
    rominfo.header_checksum = ROM[0][0x014D];
    rominfo.global_checksum[0] = ROM[0][0x014E];
    rominfo.global_checksum[1] = ROM[0][0x014F];

    /* GBC 모드 판별 */
    if (TGBC && (rominfo.gbc_flag == 0x80 || rominfo.gbc_flag == 0xC0)) {
        GBM = 1;
    }
    else {
        GBM = 0;
    }
}

/* .gb / .gbc 파일을 읽어 16KB 뱅크 단위로 적재 */
bool LoadRomFile(const char* filepath) {
    FILE* fp = fopen(filepath, "rb");
    if (!fp) return false;

    memset(ROM, 0, sizeof(ROM));
    int bank = 0;
    while (bank < 128 && fread(ROM[bank], 1, 16384, fp) > 0) {
        bank++;
    }
    fclose(fp);

    if (bank == 0) return false;

    /* 세이브 파일 경로 설정 (예: tetris.gb -> tetris.gb.sav) */
    snprintf(sav_filename, sizeof(sav_filename), "%s.sav", filepath);
    initCI();
    return true;
}

/* 배터리 백업 SRAM 불러오기 / 저장하기 */
void rdRam(void) {
    int banks = Rasn[rominfo.ram_size_code];
    if (banks <= 0 || sav_filename[0] == '\0') return;

    FILE* fp = fopen(sav_filename, "rb");
    if (fp) {
        fread(bRam, 8192, banks, fp);
        fclose(fp);
    }
}

void wrRam(void) {
    int banks = Rasn[rominfo.ram_size_code];
    if (banks <= 0 || sav_filename[0] == '\0') return;

    FILE* fp = fopen(sav_filename, "wb");
    if (fp) {
        fwrite(bRam, 8192, banks, fp);
        fclose(fp);
    }
}

/* 16비트 주소에서 1바이트 읽기 (MMU Read) */
uint8_t readM(uint16_t addr) {
    if (addr < 0x4000) {
        return ROM[0][addr];                        /* 고정 ROM Bank 0 */
    }
    else if (addr < 0x8000) {
        return ROM[CurROMBank][addr - 0x4000];      /* 전환 가능한 ROM Bank */
    }
    else if (addr < 0xA000) {
        return RAM[GBM ? vRamB : 0][addr];          /* VRAM (GBC는 Bank 0~1) */
    }
    else if (addr < 0xC000) {
        return bRam[CurRAMBank][addr - 0xA000];     /* 외부 카트리지 SRAM */
    }
    else if (addr < 0xD000) {
        return RAM[0][addr];                        /* WRAM Bank 0 */
    }
    else if (addr < 0xE000) {
        return RAM[GBM ? wRamB : 0][addr];          /* WRAM Bank 1~7 (GBC) */
    }
    else {
        return RAM[0][addr];                        /* Echo RAM, OAM, MMIO, HRAM */
    }
}

/* 16비트 주소에 1바이트 쓰기 (MMU Write & MBC & MMIO) */
void WriteM(uint16_t addr, uint8_t val) {
    /* 1. ROM 영역(0x0000 ~ 0x7FFF)에 쓰기 시도 -> MBC 뱅크 스위칭 제어 */
    if (addr < 0x8000) {
        int max_rom = Rosn[rominfo.rom_size_code];
        if (max_rom <= 0) max_rom = 2;

        switch (rominfo.cart_type) {
        case 1: case 2: case 3: /* MBC1 */
            if (addr >= 0x2000 && addr < 0x4000) {
                CurROMBank = (val > 0) ? (val & (max_rom - 1)) : 1;
            }
            else if (addr >= 0x4000 && addr < 0x6000) {
                uint8_t v = val & 0x03;
                if (mbc1mode == 0)
                    CurROMBank = (CurROMBank + (v * 32)) & 0x7F;
                else
                    CurRAMBank = v;
            }
            else if (addr >= 0x6000 && addr < 0x8000) {
                mbc1mode = val & 0x01;
            }
            break;

        case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: /* MBC3 */
            if (addr >= 0x2000 && addr < 0x4000) {
                CurROMBank = (val > 0) ? (val % max_rom) : 1;
            }
            else if (addr >= 0x4000 && addr < 0x6000) {
                CurRAMBank = val & 0x03;
            }
            break;

        case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: /* MBC5 */
            if (addr >= 0x2000 && addr < 0x3000) {
                CurROMBank = val % max_rom;
            }
            else if (addr >= 0x3000 && addr < 0x4000) {
                CurROMBank = (((val & 0x01) * 256) + (CurROMBank & 0xFF)) % max_rom;
            }
            else if (addr >= 0x4000 && addr < 0x6000) {
                if (rominfo.ram_size_code > 0)
                    CurRAMBank = val % Rasn[rominfo.ram_size_code];
            }
            break;
        }
        return;
    }

    /* 2. 일반 RAM / VRAM / SRAM 영역 쓰기 */
    if (GBM == 0) {
        if (addr >= 0xA000 && addr < 0xC000) {
            bRam[CurRAMBank][addr - 0xA000] = val;
        }
        else {
            RAM[0][addr] = val;
            if (addr > 0xE000 && addr < 0xFE00)
                RAM[0][addr - 0x2000] = val;        /* Echo RAM 동기화 */
            else if (addr > 0xC000 && addr < 0xDE00)
                RAM[0][addr + 0x2000] = val;
        }
    }
    else {
        if (addr < 0xA000)      RAM[vRamB][addr] = val;
        else if (addr < 0xC000) bRam[CurRAMBank][addr - 0xA000] = val;
        else if (addr < 0xD000) RAM[0][addr] = val;
        else if (addr < 0xE000) RAM[wRamB][addr] = val;
        else                    RAM[0][addr] = val;
    }

    /* 3. 하드웨어 I/O 레지스터(MMIO: 0xFF00 ~ 0xFFFF) 특수 동작 처리 */
    if (addr >= 0xFF00) {
        RAM[0][addr] = val;

        /* APU 사운드 레지스터 (0xFF10 ~ 0xFF3F) */
        if (addr >= 0xFF10 && addr <= 0xFF3F) {
            audio_write(addr, val);
            return;
        }

        switch (addr) {
        case 0xFF00: /* P1: 조이패드 입력 선택 */
            if ((val & 0x20) == 0x20)
                RAM[0][0xFF00] = 0xDF & (0xFF - joyval1);
            else if ((val & 0x10) == 0x10)
                RAM[0][0xFF00] = 0xEF & (0xFF - joyval2);
            else
                RAM[0][0xFF00] = 0xFF;
            break;

        case 0xFF04: /* DIV: 분주 레지스터 초기화 */
            RAM[0][0xFF04] = 0;
            break;

        case 0xFF07: /* TAC: 타이머 제어 */
            SetTimerClock(val);
            break;

        case 0xFF46: /* DMA: OAM 스프라이트 고속 복사 (160바이트) */
        {
            uint16_t src = (uint16_t)val << 8;
            for (int i = 0; i < 160; i++) {
                RAM[0][0xFE00 + i] = readM(src + i);
            }
            break;
        }

        case 0xFF47: case 0xFF48: case 0xFF49: /* DMG 흑백 팔레트(BGP, OBP0, OBP1) */
            ccolid2(val, addr - 0xFF47);
            break;
        }

        /* GBC 전용 하드웨어 레지스터 */
        if (GBM == 1) {
            switch (addr) {
            case 0xFF4D: /* KEY1: GBC 배속 전환 준비 */
                smp = val & 0x01;
                RAM[0][0xFF4D] = (uint8_t)(cpuS * 128 + smp);
                break;

            case 0xFF4F: /* VBK: VRAM 뱅크 선택 */
                vRamB = val & 0x01;
                RAM[0][0xFF4F] = (uint8_t)vRamB;
                break;

            case 0xFF51: hdmaS = (hdmaS & 0x00FF) | (val << 8); break;
            case 0xFF52: hdmaS = (hdmaS & 0xFF00) | val;        break;
            case 0xFF53: hdmaD = (hdmaD & 0x00FF) | (val << 8); break;
            case 0xFF54: hdmaD = (hdmaD & 0xFF00) | val;        break;

            case 0xFF55: /* HDMA5: GBC VRAM 고속 DMA 전송 */
            {
                hdmaD = (hdmaD & 0x1FF0) + 0x8000;
                hdmaS = hdmaS & 0xFFF0;

                if (Hdma && (val & 0x80) == 0) {
                    Hdma = false;
                    RAM[0][0xFF55] |= 0x80;
                    break;
                }

                int totalBytes = ((val & 0x7F) + 1) * 16;
                for (int i = 0; i < totalBytes; i++) {
                    RAM[vRamB][hdmaD + i] = readM((uint16_t)(hdmaS + i));
                }
                hdmaS += totalBytes;
                hdmaD += totalBytes;
                Hdma = false;
                RAM[0][0xFF55] = 0xFF;
                break;
            }

            case 0xFF68: /* BCPS/BGPI: GBC 배경 팔레트 인덱스 */
                bgpi = val & 0x3F;
                bgai = (val & 0x80) != 0;
                if (bgpi % 2)
                    RAM[0][0xFF69] = (uint8_t)(bgp[bgpi / 8][(bgpi / 2) % 4] >> 8);
                else
                    RAM[0][0xFF69] = (uint8_t)(bgp[bgpi / 8][(bgpi / 2) % 4] & 0xFF);
                break;
            case 0xFF69: /* BCPD/BGPD: GBC 배경 팔레트 데이터 */
            {
                int p = bgpi / 8;
                int c = (bgpi / 2) % 4;
                if (bgpi % 2 == 0)
                    bgp[p][c] = (bgp[p][c] & 0xFF00) | val;
                else
                    bgp[p][c] = ((bgp[p][c] & 0x00FF) | (val << 8)) & 0x7FFF;
                if (bgai) bgpi = (bgpi + 1) & 0x3F;
                WriteM(0xFF68, (uint8_t)((RAM[0][0xFF68] & 0x80) | bgpi));
                break;
            }
            case 0xFF6A: /* OCPS/OBPI: GBC 스프라이트 팔레트 인덱스 */
                objpi = val & 0x3F;
                objai = (val & 0x80) != 0;
                if (objpi % 2)
                    RAM[0][0xFF6B] = (uint8_t)(objp[objpi / 8][(objpi / 2) % 4] >> 8);
                else
                    RAM[0][0xFF6B] = (uint8_t)(objp[objpi / 8][(objpi / 2) % 4] & 0xFF);
                break;
            case 0xFF6B: /* OCPD/OBPD: GBC 스프라이트 팔레트 데이터 */
            {
                int p = objpi / 8;
                int c = (objpi / 2) % 4;
                if (objpi % 2 == 0)
                    objp[p][c] = (objp[p][c] & 0xFF00) | val;
                else
                    objp[p][c] = ((objp[p][c] & 0x00FF) | (val << 8)) & 0x7FFF;
                if (objai) objpi = (objpi + 1) & 0x3F;
                WriteM(0xFF6A, (uint8_t)((RAM[0][0xFF6A] & 0x80) | objpi));
                break;
            }
            case 0xFF70: /* SVBK: GBC WRAM 뱅크 선택 (1~7) */
                wRamB = val & 0x07;
                if (wRamB < 1) wRamB = 1;
                RAM[0][0xFF70] = (uint8_t)wRamB;
                break;
            }
        }
    }
}
/* CPU 명령어 페치 헬퍼: 현재 PC 위치의 1바이트를 읽고 PC를 1 증가 */
uint8_t pb(void) {
    uint8_t val = readM(pc);
    pc++;
    return val;
}
/* CPU 명령어 페치 헬퍼: 리틀 엔디안 2바이트(16비트)를 읽고 PC를 2 증가 */
uint16_t pw(void) {
    uint8_t lo = pb();
    uint8_t hi = pb();
    return (uint16_t)((hi << 8) | lo);
}