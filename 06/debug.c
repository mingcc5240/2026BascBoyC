#define _CRT_SECURE_NO_WARNINGS
#include "debug.h"
#include "mem.h"
#include "cpu.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>

/* 컨트롤 ID 상수 */
#define IDC_BTN_PAUSE     5001
#define IDC_BTN_STEP      5002
#define IDC_BTN_REFRESH   5003
#define IDC_BTN_VRAM_BANK 5004
#define IDC_BTN_PAL_MODE  5005
#define IDC_BTN_MAP_BASE  5006

bool g_debugPaused = false;

static HWND g_hDebugWnd = NULL;
static HWND g_hBtnPause = NULL;
static HWND g_hBtnStep = NULL;
static HWND g_hBtnVramBank = NULL;
static HWND g_hBtnPalMode = NULL;
static HWND g_hBtnMapBase = NULL;

/* 뷰어 옵션 상태 */
static int g_viewVramBank = 0;   /* 0: VRAM Bank 0, 1: GBC VRAM Bank 1 */
static int g_viewPalIdx = -1;  /* -1: DMG 기본 명암, 0~7: GBC BG Palette 0~7 */
static int g_viewMapMode = 0;   /* 0: LCDC 자동 추적, 1: 0x9800 고정, 2: 0x9C00 고정 */

/* 1. VRAM 타일 패턴 뷰어 버퍼 (16타일=128px x 24줄=192px) */
static uint16_t   vramTileBuf[192][128];
static BITMAPINFO bmiVram;

/* 2. 배경(BG) 전체 타일맵 뷰어 버퍼 (32타일=256px x 32타일=256px) */
static uint16_t   bgMapBuf[256][256];
static BITMAPINFO bmiBgMap;

/* DMG 기본 4단계 명암 팔레트 (RGB555) */
static const uint16_t dmgDefaultPal[4] = {
    (31 << 10) | (31 << 5) | 31, /* 0: 흰색 */
    (21 << 10) | (21 << 5) | 21, /* 1: 연회색 */
    (10 << 10) | (10 << 5) | 10, /* 2: 진회색 */
    0                            /* 3: 검은색 */
};

/* =========================================================================
 * LR35902 전체 명령어 역어셈블러 (Disassembler) - 명령어 바이트 길이 반환
 * ========================================================================= */
static int DisassembleOp(uint16_t addr, char* outText, size_t outSize, char* outBytes, size_t byteSize) {
    static const char* r8[8] = { "B", "C", "D", "E", "H", "L", "(HL)", "A" };
    static const char* r16[4] = { "BC", "DE", "HL", "SP" };
    static const char* r16p[4] = { "BC", "DE", "HL", "AF" };
    static const char* alu[8] = { "ADD A,", "ADC A,", "SUB", "SBC A,", "AND", "XOR", "OR", "CP" };
    static const char* rot[8] = { "RLC", "RRC", "RL", "RR", "SLA", "SRA", "SWAP", "SRL" };
    static const char* cond[4] = { "NZ", "Z", "NC", "C" };

    uint8_t op = readM(addr);
    uint8_t d8 = readM((uint16_t)(addr + 1));
    uint8_t hi = readM((uint16_t)(addr + 2));
    uint16_t d16 = (uint16_t)((hi << 8) | d8);
    int len = 1;

    /* 0xCB 확장 비트 연산 명령어 (2바이트) */
    if (op == 0xCB) {
        len = 2;
        uint8_t cb = d8;
        int reg = cb & 0x07;
        int bit = (cb >> 3) & 0x07;
        if (cb < 0x40)      snprintf(outText, outSize, "%s %s", rot[bit], r8[reg]);
        else if (cb < 0x80) snprintf(outText, outSize, "BIT %d, %s", bit, r8[reg]);
        else if (cb < 0xC0) snprintf(outText, outSize, "RES %d, %s", bit, r8[reg]);
        else                snprintf(outText, outSize, "SET %d, %s", bit, r8[reg]);
    }
    /* 0x40 ~ 0x7F: 8비트 LD & HALT */
    else if (op >= 0x40 && op <= 0x7F) {
        if (op == 0x76) snprintf(outText, outSize, "HALT");
        else            snprintf(outText, outSize, "LD %s, %s", r8[(op >> 3) & 7], r8[op & 7]);
    }
    /* 0x80 ~ 0xBF: 8비트 산술/논리 연산 */
    else if (op >= 0x80 && op <= 0xBF) {
        snprintf(outText, outSize, "%s %s", alu[(op >> 3) & 7], r8[op & 7]);
    }
    /* 기타 개별 명령어 */
    else {
        switch (op) {
        case 0x00: snprintf(outText, outSize, "NOP"); break;
        case 0x01: case 0x11: case 0x21: case 0x31:
            len = 3; snprintf(outText, outSize, "LD %s, $%04X", r16[op >> 4], d16); break;
        case 0x02: snprintf(outText, outSize, "LD (BC), A"); break;
        case 0x12: snprintf(outText, outSize, "LD (DE), A"); break;
        case 0x22: snprintf(outText, outSize, "LD (HL+), A"); break;
        case 0x32: snprintf(outText, outSize, "LD (HL-), A"); break;
        case 0x0A: snprintf(outText, outSize, "LD A, (BC)"); break;
        case 0x1A: snprintf(outText, outSize, "LD A, (DE)"); break;
        case 0x2A: snprintf(outText, outSize, "LD A, (HL+)"); break;
        case 0x3A: snprintf(outText, outSize, "LD A, (HL-)"); break;
        case 0x03: case 0x13: case 0x23: case 0x33:
            snprintf(outText, outSize, "INC %s", r16[op >> 4]); break;
        case 0x0B: case 0x1B: case 0x2B: case 0x3B:
            snprintf(outText, outSize, "DEC %s", r16[op >> 4]); break;
        case 0x09: case 0x19: case 0x29: case 0x39:
            snprintf(outText, outSize, "ADD HL, %s", r16[op >> 4]); break;
        case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x34: case 0x3C:
            snprintf(outText, outSize, "INC %s", r8[(op >> 3) & 7]); break;
        case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x35: case 0x3D:
            snprintf(outText, outSize, "DEC %s", r8[(op >> 3) & 7]); break;
        case 0x06: case 0x0E: case 0x16: case 0x1E: case 0x26: case 0x2E: case 0x36: case 0x3E:
            len = 2; snprintf(outText, outSize, "LD %s, $%02X", r8[(op >> 3) & 7], d8); break;
        case 0x07: snprintf(outText, outSize, "RLCA"); break;
        case 0x0F: snprintf(outText, outSize, "RRCA"); break;
        case 0x17: snprintf(outText, outSize, "RLA"); break;
        case 0x1F: snprintf(outText, outSize, "RRA"); break;
        case 0x27: snprintf(outText, outSize, "DAA"); break;
        case 0x2F: snprintf(outText, outSize, "CPL"); break;
        case 0x37: snprintf(outText, outSize, "SCF"); break;
        case 0x3F: snprintf(outText, outSize, "CCF"); break;
        case 0x08: len = 3; snprintf(outText, outSize, "LD ($%04X), SP", d16); break;
        case 0x10: len = 2; snprintf(outText, outSize, "STOP"); break;
        case 0x18: {
            len = 2;
            uint16_t target = (uint16_t)(addr + 2 + (int8_t)d8);
            snprintf(outText, outSize, "JR $%04X", target);
            break;
        }
        case 0x20: case 0x28: case 0x30: case 0x38: {
            len = 2;
            uint16_t target = (uint16_t)(addr + 2 + (int8_t)d8);
            snprintf(outText, outSize, "JR %s, $%04X", cond[(op >> 3) & 3], target);
            break;
        }
        case 0xC0: case 0xC8: case 0xD0: case 0xD8:
            snprintf(outText, outSize, "RET %s", cond[(op >> 3) & 3]); break;
        case 0xC9: snprintf(outText, outSize, "RET"); break;
        case 0xD9: snprintf(outText, outSize, "RETI"); break;
        case 0xC1: case 0xD1: case 0xE1: case 0xF1:
            snprintf(outText, outSize, "POP %s", r16p[(op >> 4) & 3]); break;
        case 0xC5: case 0xD5: case 0xE5: case 0xF5:
            snprintf(outText, outSize, "PUSH %s", r16p[(op >> 4) & 3]); break;
        case 0xC2: case 0xCA: case 0xD2: case 0xDA:
            len = 3; snprintf(outText, outSize, "JP %s, $%04X", cond[(op >> 3) & 3], d16); break;
        case 0xC3: len = 3; snprintf(outText, outSize, "JP $%04X", d16); break;
        case 0xE9: snprintf(outText, outSize, "JP (HL)"); break;
        case 0xC4: case 0xCC: case 0xD4: case 0xDC:
            len = 3; snprintf(outText, outSize, "CALL %s, $%04X", cond[(op >> 3) & 3], d16); break;
        case 0xCD: len = 3; snprintf(outText, outSize, "CALL $%04X", d16); break;
        case 0xC6: case 0xCE: case 0xD6: case 0xDE: case 0xE6: case 0xEE: case 0xF6: case 0xFE:
            len = 2; snprintf(outText, outSize, "%s $%02X", alu[(op >> 3) & 7], d8); break;
        case 0xC7: case 0xCF: case 0xD7: case 0xDF: case 0xE7: case 0xEF: case 0xF7: case 0xFF:
            snprintf(outText, outSize, "RST $%02X", op & 0x38); break;
        case 0xE0: len = 2; snprintf(outText, outSize, "LDH ($FF%02X), A", d8); break;
        case 0xF0: len = 2; snprintf(outText, outSize, "LDH A, ($FF%02X)", d8); break;
        case 0xE2: snprintf(outText, outSize, "LD ($FF00+C), A"); break;
        case 0xF2: snprintf(outText, outSize, "LD A, ($FF00+C)"); break;
        case 0xE8: len = 2; snprintf(outText, outSize, "ADD SP, %d", (int8_t)d8); break;
        case 0xF8: len = 2; snprintf(outText, outSize, "LD HL, SP+%d", (int8_t)d8); break;
        case 0xF9: snprintf(outText, outSize, "LD SP, HL"); break;
        case 0xEA: len = 3; snprintf(outText, outSize, "LD ($%04X), A", d16); break;
        case 0xFA: len = 3; snprintf(outText, outSize, "LD A, ($%04X)", d16); break;
        case 0xF3: snprintf(outText, outSize, "DI"); break;
        case 0xFB: snprintf(outText, outSize, "EI"); break;
        default:   snprintf(outText, outSize, "DB $%02X", op); break;
        }
    }

    if (len == 1)      snprintf(outBytes, byteSize, "%02X      ", op);
    else if (len == 2) snprintf(outBytes, byteSize, "%02X %02X   ", op, d8);
    else               snprintf(outBytes, byteSize, "%02X %02X %02X", op, d8, hi);

    return len;
}

/* =========================================================================
 * VRAM 타일 & 전체 배경(BG) 타일맵 뷰어 렌더링
 * ========================================================================= */
static inline uint16_t GetViewerColor(int palIdx, int colorId) {
    if (palIdx < 0 || palIdx > 7) {
        return dmgDefaultPal[colorId & 3];
    }
    uint16_t bgr = bgp[palIdx][colorId & 3] & 0x7FFF;
    int r = bgr & 0x1F;
    int g = (bgr >> 5) & 0x1F;
    int b = (bgr >> 10) & 0x1F;
    return (uint16_t)((r << 10) | (g << 5) | b);
}

static void RenderVramTiles(void) {
    int bank = (GBM == 1) ? g_viewVramBank : 0;

    for (int tileIdx = 0; tileIdx < 384; tileIdx++) {
        int tileX = (tileIdx % 16) * 8;
        int tileY = (tileIdx / 16) * 8;
        uint16_t baseAddr = (uint16_t)(0x8000 + tileIdx * 16);

        for (int row = 0; row < 8; row++) {
            uint8_t lo = RAM[bank][baseAddr + row * 2];
            uint8_t hi = RAM[bank][baseAddr + row * 2 + 1];

            for (int col = 0; col < 8; col++) {
                int bit = 7 - col;
                int colorId = (((hi >> bit) & 1) << 1) | ((lo >> bit) & 1);
                vramTileBuf[tileY + row][tileX + col] = GetViewerColor(g_viewPalIdx, colorId);
            }
        }
    }
}
static void RenderBgTileMap(uint16_t* outMapBase) {
    uint8_t lcdc = RAM[0][0xFF40];
    uint16_t tileData = (lcdc & 0x10) ? 0x8000 : 0x8800;
    uint16_t mapBase;
    if (g_viewMapMode == 1)      mapBase = 0x9800;
    else if (g_viewMapMode == 2) mapBase = 0x9C00;
    else                         mapBase = (lcdc & 0x08) ? 0x9C00 : 0x9800;
    if (outMapBase) *outMapBase = mapBase;
    for (int ty = 0; ty < 32; ty++) {
        for (int tx = 0; tx < 32; tx++) {
            uint16_t mapAddr = (uint16_t)(mapBase + ty * 32 + tx);
            uint8_t tNum = RAM[0][mapAddr];
            uint16_t tileptr = (tileData == 0x8000)
                ? (uint16_t)(tNum * 16)
                : (uint16_t)((tNum ^ 0x80) * 16);
            int palIdx = g_viewPalIdx;
            int vrmBank = 0;
            bool xflip = false, yflip = false;
            if (GBM == 1) {
                uint8_t attr = RAM[1][mapAddr];
                palIdx = attr & 0x07;
                vrmBank = (attr >> 3) & 0x01;
                xflip = (attr & 0x20) != 0;
                yflip = (attr & 0x40) != 0;
            }
            for (int row = 0; row < 8; row++) {
                int srcRow = yflip ? (7 - row) : row;
                uint16_t addr = (uint16_t)(tileData + tileptr + srcRow * 2);
                uint8_t lo = RAM[vrmBank][addr];
                uint8_t hi = RAM[vrmBank][addr + 1];
                for (int col = 0; col < 8; col++) {
                    int bit = xflip ? col : (7 - col);
                    int colorId = (((hi >> bit) & 1) << 1) | ((lo >> bit) & 1);
                    bgMapBuf[ty * 8 + row][tx * 8 + col] = GetViewerColor(palIdx, colorId);
                }
            }
        }
    }
}
/* =========================================================================
• 디버거 창 전체 UI 렌더링 (레지스터 + 역어셈블러 + VRAM + BG Map)
• ========================================================================= */
static void DrawDebugContents(HDC hdc) {
    HFONT hFont = (HFONT)GetStockObject(ANSI_FIXED_FONT);
    HFONT hOldFont = (HFONT)SelectObject(hdc, hFont);
    SetBkMode(hdc, TRANSPARENT);char buf[256];
    int y = 44;
    int lineH = 16;/* 1. 좌측 상단: CPU 레지스터 & 플래그 */
    TextOutA(hdc, 15, y, "=== CPU Registers ===", 21); y += lineH;
    snprintf(buf, sizeof(buf), "AF:%02X%02X  BC:%02X%02X  PC:%04X", a, f, b, c, pc);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;snprintf(buf, sizeof(buf), "DE:%02X%02X  HL:%02X%02X  SP:%04X", d, e, h, l, sp);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;snprintf(buf, sizeof(buf), "Flags: Z=%d N=%d H=%d C=%d | IME=%d",
        (f & 0x80) ? 1 : 0, (f & 0x40) ? 1 : 0,
        (f & 0x20) ? 1 : 0, (f & 0x10) ? 1 : 0, IME ? 1 : 0);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH + 4;/* 2. 좌측 중단: 실시간 역어셈블리(Disassembly) 뷰 (12줄 연속 추적) */
    TextOutA(hdc, 15, y, "=== Disassembly (PC) ===", 24); y += lineH + 2;uint16_t curAddr = pc;
    HBRUSH hHighlightBrush = CreateSolidBrush(RGB(210, 230, 255));for (int line = 0; line < 12; line++) {
        char opText[64];
        char byteText[32];
        int opLen = DisassembleOp(curAddr, opText, sizeof(opText), byteText, sizeof(byteText));if (line == 0) {
            /* 현재 PC가 실행할 명령어 줄 강조 표시 */
            RECT hlRect = { 12, y - 1, 292, y + lineH - 1 };
            FillRect(hdc, &hlRect, hHighlightBrush);
            SetTextColor(hdc, RGB(0, 50, 180));
            snprintf(buf, sizeof(buf), ">%04X: %s  %s", curAddr, byteText, opText);
        }
        else {
            SetTextColor(hdc, RGB(30, 30, 30));
            snprintf(buf, sizeof(buf), " %04X: %s  %s", curAddr, byteText, opText);
        }
        TextOutA(hdc, 15, y, buf, (int)strlen(buf));
        y += lineH;
        curAddr = (uint16_t)(curAddr + opLen);
    }
    DeleteObject(hHighlightBrush);
    SetTextColor(hdc, RGB(0, 0, 0));
    y += 6;/* 3. 좌측 하단: PPU & 인터럽트 레지스터 요약 */
    TextOutA(hdc, 15, y, "=== PPU & I/O ===", 17); y += lineH;
    snprintf(buf, sizeof(buf), "LCDC:%02X STAT:%02X LY:%02X LYC:%02X",
        RAM[0][0xFF40], RAM[0][0xFF41], RAM[0][0xFF44], RAM[0][0xFF45]);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;snprintf(buf, sizeof(buf), "SCX:%02X SCY:%02X IE:%02X IF:%02X Bnk:%d",
        RAM[0][0xFF43], RAM[0][0xFF42], RAM[0][0xFFFF], RAM[0][0xFF0F], CurROMBank);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf));/* 4. 중앙: VRAM 타일 패턴 뷰어 (2배 확대: 256 x 384) */
    SetStretchBltMode(hdc, COLORONCOLOR);
    HBRUSH hNullBrush = (HBRUSH)GetStockObject(NULL_BRUSH);
    HBRUSH hOldBrush = (HBRUSH)SelectObject(hdc, hNullBrush);int tileViewerX = 305;
    int tileViewerY = 48;
    snprintf(buf, sizeof(buf), "VRAM Tiles [Bank %d | %s]",
        (GBM == 1) ? g_viewVramBank : 0,
        (g_viewPalIdx < 0) ? "DMG" : "GBC Pal");
    TextOutA(hdc, tileViewerX, 28, buf, (int)strlen(buf));RenderVramTiles();
    StretchDIBits(hdc, tileViewerX, tileViewerY, 256, 384,
        0, 0, 128, 192, vramTileBuf, &bmiVram, DIB_RGB_COLORS, SRCCOPY);
    Rectangle(hdc, tileViewerX - 1, tileViewerY - 1, tileViewerX + 257, tileViewerY + 385);/* 5. 우측: 전체 배경(BG) 타일맵 뷰어 (256 x 256) + 카메라 뷰포트 표시 */
    int mapViewerX = 580;
    int mapViewerY = 48;
    uint16_t activeMapBase = 0x9800;
    RenderBgTileMap(&activeMapBase);snprintf(buf, sizeof(buf), "BG Tile Map (0x%04X - 256x256)", activeMapBase);
    TextOutA(hdc, mapViewerX, 28, buf, (int)strlen(buf));StretchDIBits(hdc, mapViewerX, mapViewerY, 256, 256,
        0, 0, 256, 256, bgMapBuf, &bmiBgMap, DIB_RGB_COLORS, SRCCOPY);
    Rectangle(hdc, mapViewerX - 1, mapViewerY - 1, mapViewerX + 257, mapViewerY + 257);/* 현재 LCD 화면(160x144) 카메라 스크롤 영역 빨간 사각형 표시 */
    HPEN hRedPen = CreatePen(PS_SOLID, 1, RGB(255, 40, 40));
    HPEN hOldPen = (HPEN)SelectObject(hdc, hRedPen);int scx = RAM[0][0xFF43];
    int scy = RAM[0][0xFF42];
    int right = (scx + 160) & 255;
    int bottom = (scy + 144) & 255;if (scx + 160 <= 256) {
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + scx + 160, mapViewerY + scy);
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + bottom, NULL);
        LineTo(hdc, mapViewerX + scx + 160, mapViewerY + bottom);
    }
    else {
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + 256, mapViewerY + scy);
        MoveToEx(hdc, mapViewerX, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + scy);MoveToEx(hdc, mapViewerX + scx, mapViewerY + bottom, NULL);
        LineTo(hdc, mapViewerX + 256, mapViewerY + bottom);
        MoveToEx(hdc, mapViewerX, mapViewerY + bottom, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + bottom);
    }if (scy + 144 <= 256) {
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + scx, mapViewerY + scy + 144);
        MoveToEx(hdc, mapViewerX + right, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + scy + 144);
    }
    else {
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + scx, mapViewerY + 256);
        MoveToEx(hdc, mapViewerX + scx, mapViewerY, NULL);
        LineTo(hdc, mapViewerX + scx, mapViewerY + bottom);MoveToEx(hdc, mapViewerX + right, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + 256);
        MoveToEx(hdc, mapViewerX + right, mapViewerY, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + bottom);
    }TextOutA(hdc, mapViewerX, mapViewerY + 266, "* 빨간 테두리: 현재 화면 카메라(SCX, SCY)", 41);/* GBC 팔레트 미리보기 (우측 하단 여백 활용) */
    if (GBM == 1) {
        TextOutA(hdc, mapViewerX, mapViewerY + 295, "GBC BG Palettes (0~7):", 22);
        for (int p = 0; p < 8; p++) {
            for (int cIdx = 0; cIdx < 4; cIdx++) {
                uint16_t bgr = bgp[p][cIdx] & 0x7FFF;
                COLORREF rgb = RGB((bgr & 0x1F) * 8, ((bgr >> 5) & 0x1F) * 8, ((bgr >> 10) & 0x1F) * 8);
                HBRUSH br = CreateSolidBrush(rgb);
                RECT cell = { mapViewerX + p * 32 + cIdx * 7, mapViewerY + 315,
                mapViewerX + p * 32 + cIdx * 7 + 7, mapViewerY + 331 };
                FillRect(hdc, &cell, br);
                DeleteObject(br);
            }
        }
    }SelectObject(hdc, hOldPen);
    DeleteObject(hRedPen);
    SelectObject(hdc, hOldBrush);
    SelectObject(hdc, hOldFont);
}
/* 디버거 윈도우 프로시저 */
static LRESULT CALLBACK DebugWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_hBtnPause = CreateWindowA("BUTTON", "Pause", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            15, 8, 75, 25, hwnd, (HMENU)IDC_BTN_PAUSE, NULL, NULL);
        g_hBtnStep = CreateWindowA("BUTTON", "Step (1 Op)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            95, 8, 90, 25, hwnd, (HMENU)IDC_BTN_STEP, NULL, NULL);
        CreateWindowA("BUTTON", "Refresh", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            190, 8, 70, 25, hwnd, (HMENU)IDC_BTN_REFRESH, NULL, NULL);
        g_hBtnVramBank = CreateWindowA("BUTTON", "VRAM: Bank 0", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            305, 4, 115, 22, hwnd, (HMENU)IDC_BTN_VRAM_BANK, NULL, NULL);
        g_hBtnPalMode = CreateWindowA("BUTTON", "Pal: DMG", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            425, 4, 135, 22, hwnd, (HMENU)IDC_BTN_PAL_MODE, NULL, NULL);
        g_hBtnMapBase = CreateWindowA("BUTTON", "Map: Auto (LCDC)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            580, 4, 145, 22, hwnd, (HMENU)IDC_BTN_MAP_BASE, NULL, NULL);
        EnableWindow(g_hBtnStep, g_debugPaused);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == IDC_BTN_PAUSE) {
            g_debugPaused = !g_debugPaused;
            SetWindowTextA(g_hBtnPause, g_debugPaused ? "Resume" : "Pause");
            EnableWindow(g_hBtnStep, g_debugPaused);
            InvalidateRect(hwnd, NULL, TRUE);
        }
        else if (id == IDC_BTN_STEP && g_debugPaused) {
            RunCycles2();
            IntReq();
            InvalidateRect(hwnd, NULL, TRUE);
        }
        else if (id == IDC_BTN_REFRESH) {
            InvalidateRect(hwnd, NULL, TRUE);
        }
        else if (id == IDC_BTN_VRAM_BANK) {
            g_viewVramBank = (g_viewVramBank == 0) ? 1 : 0;
            SetWindowTextA(g_hBtnVramBank, g_viewVramBank ? "VRAM: Bank 1" : "VRAM: Bank 0");
            InvalidateRect(hwnd, NULL, TRUE);
        }
        else if (id == IDC_BTN_PAL_MODE) {
            g_viewPalIdx++;
            if (g_viewPalIdx > 7) g_viewPalIdx = -1;
            char label[32];
            if (g_viewPalIdx < 0) snprintf(label, sizeof(label), "Pal: DMG");
            else                  snprintf(label, sizeof(label), "Pal: GBC BG #%d", g_viewPalIdx);
            SetWindowTextA(g_hBtnPalMode, label);
            InvalidateRect(hwnd, NULL, TRUE);
        }
        else if (id == IDC_BTN_MAP_BASE) {
            g_viewMapMode = (g_viewMapMode + 1) % 3;
            if (g_viewMapMode == 0)      SetWindowTextA(g_hBtnMapBase, "Map: Auto (LCDC)");
            else if (g_viewMapMode == 1) SetWindowTextA(g_hBtnMapBase, "Map: 0x9800");
            else                         SetWindowTextA(g_hBtnMapBase, "Map: 0x9C00");
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, (HBRUSH)(COLOR_BTNFACE + 1));
        DrawDebugContents(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CLOSE:
        CloseDebugWindow();
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}
void OpenDebugWindow(HINSTANCE hInst, HWND hParent) {
    if (g_hDebugWnd != NULL) {
        SetForegroundWindow(g_hDebugWnd);
        return;
    }
    ZeroMemory(&bmiVram, sizeof(BITMAPINFO));
    bmiVram.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmiVram.bmiHeader.biWidth = 128;
    bmiVram.bmiHeader.biHeight = -192;
    bmiVram.bmiHeader.biPlanes = 1;
    bmiVram.bmiHeader.biBitCount = 16;
    bmiVram.bmiHeader.biCompression = BI_RGB;
    ZeroMemory(&bmiBgMap, sizeof(BITMAPINFO));
    bmiBgMap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmiBgMap.bmiHeader.biWidth = 256;
    bmiBgMap.bmiHeader.biHeight = -256;
    bmiBgMap.bmiHeader.biPlanes = 1;
    bmiBgMap.bmiHeader.biBitCount = 16;
    bmiBgMap.bmiHeader.biCompression = BI_RGB;
    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = DebugWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = "BasicBoyDebuggerWnd";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wc);
    RECT rc = { 0, 0, 855, 455 };
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE);
    g_hDebugWnd = CreateWindowExA(
        0, "BasicBoyDebuggerWnd", "CPU Debugger, Disassembler & VRAM/Map Viewer",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        hParent, NULL, hInst, NULL
    );
    ShowWindow(g_hDebugWnd, SW_SHOW);
}
void CloseDebugWindow(void) {
    if (g_hDebugWnd != NULL) {
        g_debugPaused = false;
        DestroyWindow(g_hDebugWnd);
        g_hDebugWnd = NULL;
    }
}
bool IsDebugWindowOpen(void) {
    return g_hDebugWnd != NULL;
}
void UpdateDebugWindow(void) {
    if (g_hDebugWnd != NULL) {
        InvalidateRect(g_hDebugWnd, NULL, FALSE);
    }
}