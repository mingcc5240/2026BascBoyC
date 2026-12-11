#include "ppu.h"
#include "mem.h"
#include <stdlib.h>

/* 프레임 버퍼 정의 */
uint16_t Vram[144][160];
uint16_t Vram2x[288][320];
uint16_t Vram3x[432][480];

/* 렌더링 옵션 및 상태 */
bool bgv  = true;
bool wv   = true;
bool objv = true;

bool Scale2x = false;
bool Scale3x = false;

int  FPS   = 0;
int  fskip = 1;
int  fmode = 0;
bool Skipf = false;
bool lfp   = true;

static int lastline = -1;

/* 팔레트 및 룩업 테이블 */
static uint16_t colid[4];               /* DMG 기본 4단계 명암 */
static uint16_t colid2[3][2][2];        /* [팔레트(BGP/OBP0/OBP1)][HighBit][LowBit] */
static uint16_t gbcP[32768];            /* GBC BGR555 -> Windows RGB555 변환 LUT */
static uint8_t  mir[256];               /* X-Flip용 8비트 좌우 반전 테이블 */
static uint16_t tcls[20];               /* GBC 스프라이트 우선순위 판정용 배경 0번 색 캐시 */

/* Windows GDI BITMAPINFO 헤더 (Top-Down 16-bit RGB555) */
static BITMAPINFO bmi1x;
static BITMAPINFO bmi2x;
static BITMAPINFO bmi3x;

/* 15비트 RGB 합성 헬퍼 (R: 0~31, G: 0~31, B: 0~31) */
static inline uint16_t rgb15(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)((r << 10) | (g << 5) | b);
}

/* =========================================================================
 * PPU 및 GDI 비트맵 헤더 초기화
 * ========================================================================= */
void InitPPU(void) {
    /* 1. 좌우 반전(X-Flip) 룩업 테이블 생성 */
    for (int i = 0; i < 256; i++) {
        mir[i] = (uint8_t)(
            ((i & 0x80) >> 7) | ((i & 0x40) >> 5) | ((i & 0x20) >> 3) | ((i & 0x10) >> 1) |
            ((i & 0x08) << 1) | ((i & 0x04) << 3) | ((i & 0x02) << 5) | ((i & 0x01) << 7)
        );
    }

    /* 2. GBC 색상(BGR555) -> Windows DIB(RGB555) 변환 테이블 */
    for (int i = 0; i < 32768; i++) {
        int r = i & 0x1F;
        int g = (i >> 5) & 0x1F;
        int b = (i >> 10) & 0x1F;
        gbcP[i] = (uint16_t)((r << 10) | (g << 5) | b);
    }

    /* 3. DMG 기본 4단계 그레이스케일 팔레트 초기화 */
    colid[0] = rgb15(31, 31, 31); /* 0: 흰색 */
    colid[1] = rgb15(21, 21, 21); /* 1: 연한 회색 */
    colid[2] = rgb15(10, 10, 10); /* 2: 진한 회색 */
    colid[3] = rgb15(0,  0,  0);  /* 3: 검은색 */

    ccolid2(0xE4, 0);
    ccolid2(0xE4, 1);
    ccolid2(0xE4, 2);

    /* 4. Win32 StretchDIBits용 BITMAPINFO 구조체 설정 */
    ZeroMemory(&bmi1x, sizeof(BITMAPINFO));
    bmi1x.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi1x.bmiHeader.biWidth       = 160;
    bmi1x.bmiHeader.biHeight      = -144; /* 음수: Top-Down(위에서 아래로) 그리기 */
    bmi1x.bmiHeader.biPlanes      = 1;
    bmi1x.bmiHeader.biBitCount    = 16;
    bmi1x.bmiHeader.biCompression = BI_RGB;

    bmi2x = bmi1x;
    bmi2x.bmiHeader.biWidth  = 320;
    bmi2x.bmiHeader.biHeight = -288;

    bmi3x = bmi1x;
    bmi3x.bmiHeader.biWidth  = 480;
    bmi3x.bmiHeader.biHeight = -432;

    lastline = -1;
}

/* DMG 팔레트 레지스터(0xFF47 BGP, 0xFF48 OBP0, 0xFF49 OBP1) 갱신 */
void ccolid2(uint8_t col, int target) {
    if (target < 0 || target > 2) return;
    colid2[target][0][0] = colid[(col >> 0) & 0x03]; /* ID 0 (High=0, Low=0) */
    colid2[target][0][1] = colid[(col >> 2) & 0x03]; /* ID 1 (High=0, Low=1) */
    colid2[target][1][0] = colid[(col >> 4) & 0x03]; /* ID 2 (High=1, Low=0) */
    colid2[target][1][1] = colid[(col >> 6) & 0x03]; /* ID 3 (High=1, Low=1) */
}

/* =========================================================================
 * [DMG] 흑백 게임보이 스캔라인 렌더링 (Drawline4)
 * ========================================================================= */
void Drawline4(void) {
    int curline = RAM[0][0xFF44]; /* LY 레지스터 */
    if (curline == lastline || curline >= 144) return;
    lastline = curline;

    uint8_t lcdc = RAM[0][0xFF40];
    if ((lcdc & 0x80) == 0) return; /* LCD 꺼짐 상태 */

    uint16_t tileData = (lcdc & 0x10) ? 0x8000 : 0x8800;

    /* [1] Background (배경) 그리기 */
    if (bgv) {
        uint16_t tilemap = (lcdc & 0x08) ? 0x9C00 : 0x9800;
        int xoffset = RAM[0][0xFF43]; /* SCX */
        int yoffset = (RAM[0][0xFF42] + curline) & 0xFF; /* SCY + LY */

        int ys = yoffset / 8;
        int xs = xoffset / 8;
        int lineInTile = (yoffset & 7) * 2;
        int startX = -(xoffset & 7);

        uint16_t mapRowAddr = (uint16_t)(tilemap + ys * 32);

        for (int x = startX; x < 160; x += 8) {
            uint8_t tNum = RAM[0][mapRowAddr + xs];
            uint16_t tileptr = (tileData == 0x8000) ? (tNum * 16) : ((tNum ^ 0x80) * 16);
            xs = (xs + 1) & 31;

            uint16_t memptr = (uint16_t)(tileData + tileptr + lineInTile);
            uint8_t mv2 = RAM[0][memptr];     /* Low Plane */
            uint8_t mv1 = RAM[0][memptr + 1]; /* High Plane */

            for (int bitPos = 7; bitPos >= 0; bitPos--) {
                int px = x + bitPos;
                if (px >= 0 && px < 160) {
                    Vram[curline][px] = colid2[0][mv1 & 1][mv2 & 1];
                }
                mv1 >>= 1;
                mv2 >>= 1;
            }
        }
    }

    /* [2] Window (윈도우 창) 그리기 */
    int winY = RAM[0][0xFF4A]; /* WY */
    int winX = RAM[0][0xFF4B]; /* WX */

    if ((lcdc & 0x20) && wv && (curline >= winY) && (winX < 167)) {
        uint16_t tilemap = (lcdc & 0x40) ? 0x9C00 : 0x9800;
        int yoffset = curline - winY;
        tilemap += (uint16_t)((yoffset / 8) * 32);
        int lineInTile = (yoffset & 7) * 2;

        for (int x = winX - 7; x < 160; x += 8) {
            uint8_t wTile = RAM[0][tilemap++];
            uint16_t tileptr = (tileData == 0x8000) ? (wTile * 16) : ((wTile ^ 0x80) * 16);

            uint16_t memptr = (uint16_t)(tileData + tileptr + lineInTile);
            uint8_t mv2 = RAM[0][memptr];
            uint8_t mv1 = RAM[0][memptr + 1];

            for (int bitPos = 7; bitPos >= 0; bitPos--) {
                int px = x + bitPos;
                if (px >= 0 && px < 160) {
                    Vram[curline][px] = colid2[0][mv1 & 1][mv2 & 1];
                }
                mv1 >>= 1;
                mv2 >>= 1;
            }
        }
    }

    /* [3] Sprites (OBJ 캐릭터) 그리기 - OAM(0xFE00 ~ 0xFE9F) */
    if ((lcdc & 0x02) && objv) {
        int spriteSizeY = (lcdc & 0x04) ? 16 : 8;
        int sprCount = 0;
        uint16_t cid0 = colid2[0][0][0]; /* 배경 0번 투명 기준 색상 */

        for (int oam = 0xFE9C; oam >= 0xFE00; oam -= 4) {
            int sprY = RAM[0][oam] - 16;
            if (curline >= sprY && curline < (sprY + spriteSizeY)) {
                int sprX = RAM[0][oam + 1] - 8;
                if (sprX > -8 && sprX < 160) {
                    sprCount++;

                    uint8_t sprAttr = RAM[0][oam + 3];
                    bool bgPriority = (sprAttr & 0x80) != 0;
                    int spat = ((sprAttr & 0x10) >> 4) + 1; /* OBP0(1) 또는 OBP1(2) */

                    uint16_t tileptr = (spriteSizeY == 8)
                        ? (RAM[0][oam + 2] * 16)
                        : ((RAM[0][oam + 2] & 0xFE) * 16);

                    int lineInSpr = curline - sprY;
                    if (sprAttr & 0x40) lineInSpr = (spriteSizeY - 1) - lineInSpr; /* Y-Flip */

                    uint16_t memptr = (uint16_t)(0x8000 + tileptr + lineInSpr * 2);
                    uint8_t mv1, mv2;
                    if (sprAttr & 0x20) { /* X-Flip */
                        mv1 = mir[RAM[0][memptr + 1]];
                        mv2 = mir[RAM[0][memptr]];
                    } else {
                        mv1 = RAM[0][memptr + 1];
                        mv2 = RAM[0][memptr];
                    }

                    for (int bitPos = 7; bitPos >= 0; bitPos--) {
                        int px = sprX + bitPos;
                        if (px >= 0 && px < 160) {
                            int cIdx = (mv1 & 1) | ((mv2 & 1) << 1);
                            if (cIdx != 0) { /* 0번 색상은 투명 */
                                if (!bgPriority || (Vram[curline][px] == cid0)) {
                                    Vram[curline][px] = colid2[spat][mv1 & 1][mv2 & 1];
                                }
                            }
                        }
                        mv1 >>= 1;
                        mv2 >>= 1;
                    }

                    if (sprCount >= 10) break; /* 하드웨어 규칙: 한 줄당 최대 10개 스프라이트 */
                }
            }
        }
    }
}

/* =========================================================================
 * [GBC] 게임보이 컬러 스캔라인 렌더링 (Drawline)
 * ========================================================================= */
void Drawline(void) {
    int curline = RAM[0][0xFF44];
    if (curline == lastline || curline >= 144) return;
    lastline = curline;

    uint8_t lcdc = RAM[0][0xFF40];
    if ((lcdc & 0x80) == 0) return;

    uint16_t tileData = (lcdc & 0x10) ? 0x8000 : 0x8800;
    uint16_t ccid[2][2];

    /* [1] GBC Background */
    if (bgv) {
        uint16_t tilemap = (lcdc & 0x08) ? 0x9C00 : 0x9800;
        int xoffset = RAM[0][0xFF43];
        int yoffset = (RAM[0][0xFF42] + curline) & 0xFF;

        int ys = yoffset / 8;
        int xs = xoffset / 8;
        int lineInTile = yoffset & 7;
        int startX = -(xoffset & 7);

        uint16_t mapRowAddr = (uint16_t)(tilemap + ys * 32);

        for (int x = startX; x < 160; x += 8) {
            uint16_t tileEntry = (uint16_t)(mapRowAddr + xs);
            uint8_t tNum = RAM[0][tileEntry];
            uint16_t tileptr = (tileData == 0x8000) ? (tNum * 16) : ((tNum ^ 0x80) * 16);

            /* VRAM Bank 1에서 GBC 타일 속성 읽기 */
            uint8_t bgat = RAM[1][tileEntry];
            int ccp      = bgat & 0x07;
            int vrm      = (bgat >> 3) & 0x01;
            bool xflip   = (bgat & 0x20) != 0;
            bool yflip   = (bgat & 0x40) != 0;

            if (x >= 0 && x < 160) {
                tcls[x / 8] = gbcP[bgp[ccp][0] & 0x7FFF];
            }

            ccid[0][0] = gbcP[bgp[ccp][0] & 0x7FFF];
            ccid[0][1] = gbcP[bgp[ccp][1] & 0x7FFF];
            ccid[1][0] = gbcP[bgp[ccp][2] & 0x7FFF];
            ccid[1][1] = gbcP[bgp[ccp][3] & 0x7FFF];

            uint16_t memptr = yflip? (uint16_t)(tileData + tileptr + (14 - lineInTile * 2)) : (uint16_t)(tileData + tileptr + (lineInTile * 2));
uint8_t mv1 = xflip ? mir[RAM[vrm][memptr + 1]] : RAM[vrm][memptr + 1];
uint8_t mv2 = xflip ? mir[RAM[vrm][memptr]]     : RAM[vrm][memptr];
xs = (xs + 1) & 31;
for (int px = 7; px >= 0; px--) {
int scrX = x + px;
if (scrX >= 0 && scrX < 160) {
Vram[curline][scrX] = ccid[mv1 & 1][mv2 & 1];
}
mv1 >>= 1;
mv2 >>= 1;
}
}
}
/* [2] GBC Window */
int winY = RAM[0][0xFF4A];
int winX = RAM[0][0xFF4B] - 7;
if ((lcdc & 0x20) && wv && (curline >= winY) && (winX < 160)) {
uint16_t winTileMapBase = (lcdc & 0x40) ? 0x9C00 : 0x9800;
int yoffset = curline - winY;
int wy = yoffset / 8;
int lineInTile = yoffset & 7;
int wx = 0;
uint16_t winRowAddr = (uint16_t)(winTileMapBase + wy * 32);
for (int x = winX; x < 160; x += 8) {
uint16_t winTileEntry = (uint16_t)(winRowAddr + (wx & 31));
wx++;
uint8_t tNum = RAM[0][winTileEntry];
uint16_t memptr;
if (tileData == 0x8000) {
memptr = (uint16_t)(0x8000 + tNum * 16);
} else {
int8_t sTile = (int8_t)tNum;
memptr = (uint16_t)(0x9000 + sTile * 16);
}
uint8_t bgat = RAM[1][winTileEntry];
int ccp      = bgat & 0x07;
int vrm      = (bgat >> 3) & 0x01;
bool xflip   = (bgat & 0x20) != 0;
bool yflip   = (bgat & 0x40) != 0;
ccid[0][0] = gbcP[bgp[ccp][0] & 0x7FFF];
ccid[0][1] = gbcP[bgp[ccp][1] & 0x7FFF];
ccid[1][0] = gbcP[bgp[ccp][2] & 0x7FFF];
ccid[1][1] = gbcP[bgp[ccp][3] & 0x7FFF];
memptr += yflip ? (14 - lineInTile * 2) : (lineInTile * 2);
uint8_t mv1 = xflip ? mir[RAM[vrm][memptr + 1]] : RAM[vrm][memptr + 1];
uint8_t mv2 = xflip ? mir[RAM[vrm][memptr]]     : RAM[vrm][memptr];
for (int px = 7; px >= 0; px--) {
int scrX = x + px;
if (scrX >= 0 && scrX < 160) {
Vram[curline][scrX] = ccid[mv1 & 1][mv2 & 1];
}
mv1 >>= 1;
mv2 >>= 1;
}
}
}
/* [3] GBC Sprites */
if ((lcdc & 0x02) && objv) {
int spriteSizeY = (lcdc & 0x04) ? 16 : 8;
int sprCount = 0;
for (int oam = 0xFE9C; oam >= 0xFE00; oam -= 4) {
int sprY = RAM[0][oam] - 16;
if (curline >= sprY && curline < (sprY + spriteSizeY)) {
int sprX = RAM[0][oam + 1] - 8;
if (sprX > -8 && sprX < 160) {
sprCount++;
uint8_t sprAttr = RAM[0][oam + 3];
bool bgPriority = (sprAttr & 0x80) != 0;
int vrm = (sprAttr >> 3) & 0x01;
int ccp = sprAttr & 0x07;
uint16_t tileptr = (spriteSizeY == 8)
? (RAM[0][oam + 2] * 16)
: ((RAM[0][oam + 2] & 0xFE) * 16);
ccid[0][0] = gbcP[objp[ccp][0] & 0x7FFF];
ccid[0][1] = gbcP[objp[ccp][1] & 0x7FFF];
ccid[1][0] = gbcP[objp[ccp][2] & 0x7FFF];
ccid[1][1] = gbcP[objp[ccp][3] & 0x7FFF];
int lineInSpr = curline - sprY;
if (sprAttr & 0x40) lineInSpr = (spriteSizeY - 1) - lineInSpr;
uint16_t memptr = (uint16_t)(0x8000 + tileptr + lineInSpr * 2);
uint8_t mv1 = (sprAttr & 0x20) ? mir[RAM[vrm][memptr + 1]] : RAM[vrm][memptr + 1];
uint8_t mv2 = (sprAttr & 0x20) ? mir[RAM[vrm][memptr]]     : RAM[vrm][memptr];
for (int px = 7; px >= 0; px--) {
int scrX = sprX + px;
if (scrX >= 0 && scrX < 160) {
int b1 = mv1 & 1;
int b2 = mv2 & 1;
if ((b1 | b2) != 0) {
if (!bgPriority || (Vram[curline][scrX] == tcls[scrX / 8])) {
Vram[curline][scrX] = ccid[b1][b2];
}
}
}
mv1 >>= 1;
mv2 >>= 1;
}
if (sprCount >= 10) break;
}
}
}
}
}
/* =========================================================================
? [심화 학습] Scale2x (EPX) 픽셀 아트 2배 업스케일링 (160x144 -> 320x288)
? ========================================================================= */
void ApplyScale2x(void) {
for (int y = 0; y < 144; y++) {
int dy = y * 2;
for (int x = 0; x < 160; x++) {
int dx = x * 2;
uint16_t p = Vram[y][x];
uint16_t a = (y > 0)   ? Vram[y - 1][x] : p;
uint16_t b = (x < 159) ? Vram[y][x + 1] : p;
uint16_t c = (y < 143) ? Vram[y + 1][x] : p;
uint16_t d = (x > 0)   ? Vram[y][x - 1] : p;Vram2x[dy][dx]         = (d == a && c != a && d != b) ? a : p;
Vram2x[dy][dx + 1]     = (a == b && a != c && b != d) ? b : p;
Vram2x[dy + 1][dx]     = (d == c && d != a && c != b) ? c : p;
Vram2x[dy + 1][dx + 1] = (b == c && b != a && c != d) ? c : p;
}
}
}
/* =========================================================================
? [심화 학습] 3xBR 고품질 대각선 보간 업스케일링 (160x144 -> 480x432)
? ========================================================================= */
static inline int ColorDist15(uint16_t c1, uint16_t c2) {
if (c1 == c2) return 0;
int r = abs(((c1 >> 10) & 0x1F) - ((c2 >> 10) & 0x1F));
int g = abs(((c1 >> 5)  & 0x1F) - ((c2 >> 5)  & 0x1F));
int b = abs((c1 & 0x1F)         - (c2 & 0x1F));
return (r * 3) + (g * 6) + (b * 2);
}
static inline uint16_t Blend75_15(uint16_t c1, uint16_t c2) {
uint16_t mid = (uint16_t)(((c1 & 0x7BDE) >> 1) + ((c2 & 0x7BDE) >> 1));
return (uint16_t)(((c1 & 0x7BDE) >> 1) + ((mid & 0x7BDE) >> 1));
}
static void Filt3xBR(
uint16_t PE, uint16_t PI, uint16_t PH, uint16_t PF,
uint16_t PG, uint16_t PC, uint16_t PD, uint16_t PB,
uint16_t H5, uint16_t F4, uint16_t I5, uint16_t I4,
uint16_t* N2, uint16_t* N5, uint16_t* N6, uint16_t* N7, uint16_t* N8)
{
if (PE == PH || PE == PF) return;
int e = ColorDist15(PE, PC) + ColorDist15(PE, PG) + ColorDist15(PI, H5) + ColorDist15(PI, F4) + 4 * ColorDist15(PH, PF);
int i = ColorDist15(PH, PD) + ColorDist15(PH, I5) + ColorDist15(PF, I4) + ColorDist15(PF, PB) + 4 * ColorDist15(PE, PI);
if (e < i) {
uint16_t px = (ColorDist15(PE, PF) <= ColorDist15(PE, PH)) ? PF : PH;
int dFG = ColorDist15(PF, PG);
int dHC = ColorDist15(PH, PC);
bool edrLeft = (dFG * 2 <= dHC) && (PE != PG) && (PD != PG);
bool edrUp   = (dHC * 2 <= dFG) && (PE != PC) && (PB != PC);
if (edrLeft && !edrUp) {
*N8 = px;
*N7 = Blend75_15(px, *N7);
*N6 = Blend75_15(*N6, px);
} else if (edrUp && !edrLeft) {
*N8 = px;
*N5 = Blend75_15(px, *N5);
*N2 = Blend75_15(*N2, px);
} else {
*N8 = Blend75_15(px, *N8);
*N5 = Blend75_15(*N5, px);
*N7 = Blend75_15(*N7, px);
}
}
}
void Apply3xBR(void) {
for (int y = 0; y < 144; y++) {
int dy = y * 3;
int ym1 = (y > 0) ? y - 1 : 0;
int ym2 = (y > 1) ? y - 2 : ym1;
int yp1 = (y < 143) ? y + 1 : 143;
int yp2 = (y < 142) ? y + 2 : yp1;
for (int x = 0; x < 160; x++) {
int dx = x * 3;
int xm1 = (x > 0) ? x - 1 : 0;
int xm2 = (x > 1) ? x - 2 : xm1;
int xp1 = (x < 159) ? x + 1 : 159;
int xp2 = (x < 158) ? x + 2 : xp1;
uint16_t A1 = Vram[ym2][xm1], B1 = Vram[ym2][x], C1 = Vram[ym2][xp1];
uint16_t A0 = Vram[ym1][xm2], PA = Vram[ym1][xm1], PB = Vram[ym1][x], PC = Vram[ym1][xp1], C4 = Vram[ym1][xp2];
uint16_t D0 = Vram[y][xm2],   PD = Vram[y][xm1],   PE = Vram[y][x],   PF = Vram[y][xp1],   F4 = Vram[y][xp2];
uint16_t G0 = Vram[yp1][xm2], PG = Vram[yp1][xm1], PH = Vram[yp1][x], PI = Vram[yp1][xp1], I4 = Vram[yp1][xp2];
uint16_t G5 = Vram[yp2][xm1], H5 = Vram[yp2][x],   I5 = Vram[yp2][xp1];
uint16_t E0 = PE, E1 = PE, E2 = PE;
uint16_t E3 = PE, E4 = PE, E5 = PE;
uint16_t E6 = PE, E7 = PE, E8 = PE;
Filt3xBR(PE, PI, PH, PF, PG, PC, PD, PB, H5, F4, I5, I4, &E2, &E5, &E6, &E7, &E8);
Filt3xBR(PE, PC, PF, PB, PI, PA, PH, PD, F4, B1, C4, C1, &E0, &E1, &E8, &E5, &E2);
Filt3xBR(PE, PA, PB, PD, PC, PG, PF, PH, B1, D0, A1, A0, &E6, &E3, &E2, &E1, &E0);
Filt3xBR(PE, PG, PD, PH, PA, PI, PB, PF, D0, H5, G0, G5, &E8, &E7, &E0, &E3, &E6);
Vram3x[dy][dx]     = E0; Vram3x[dy][dx + 1]     = E1; Vram3x[dy][dx + 2]     = E2;
Vram3x[dy + 1][dx] = E3; Vram3x[dy + 1][dx + 1] = E4; Vram3x[dy + 1][dx + 2] = E5;
Vram3x[dy + 2][dx] = E6; Vram3x[dy + 2][dx + 1] = E7; Vram3x[dy + 2][dx + 2] = E8;
}
}
}
/* =========================================================================
? Win32 GDI 화면 출력 (StretchDIBits)
? ========================================================================= */
void DrawScreen(HWND hwnd, HDC hdc, int destW, int destH) {
(void)hwnd;
FPS++;if (fmode == 0) {
if ((FPS % fskip) > 0) { Skipf = true; return; }
} else {
if ((FPS % fskip) == 0) { Skipf = true; return; }
}Skipf = false;
SetStretchBltMode(hdc, COLORONCOLOR); /* 도트 그래픽을 선명하게 최근접 이웃 확대 */if (Scale3x) {
Apply3xBR();
StretchDIBits(hdc, 0, 0, destW, destH, 0, 0, 480, 432, Vram3x, &bmi3x, DIB_RGB_COLORS, SRCCOPY);
} else if (Scale2x) {
ApplyScale2x();
StretchDIBits(hdc, 0, 0, destW, destH, 0, 0, 320, 288, Vram2x, &bmi2x, DIB_RGB_COLORS, SRCCOPY);
} else {
StretchDIBits(hdc, 0, 0, destW, destH, 0, 0, 160, 144, Vram, &bmi1x, DIB_RGB_COLORS, SRCCOPY);
}
}

