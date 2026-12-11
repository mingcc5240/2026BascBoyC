#define _CRT_SECURE_NO_WARNINGS
#include "debug.h"
#include "mem.h"
#include "cpu.h"
#include <stdio.h>
#include <stdint.h>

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

/* 뷰어에서 선택한 팔레트(DMG 또는 GBC BG Palette 0~7)로 15비트 색상 반환 */
static inline uint16_t GetViewerColor(int palIdx, int colorId) {
    if (palIdx < 0 || palIdx > 7) {
        return dmgDefaultPal[colorId & 3];
    }
    /* GBC BGR555 -> Windows DIB RGB555 변환 */
    uint16_t bgr = bgp[palIdx][colorId & 3] & 0x7FFF;
    int r = bgr & 0x1F;
    int g = (bgr >> 5) & 0x1F;
    int b = (bgr >> 10) & 0x1F;
    return (uint16_t)((r << 10) | (g << 5) | b);
}

/* [뷰어 1] VRAM 0x8000 ~ 0x97FF (384개 타일) 디코딩 */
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

/* [뷰어 2] 전체 배경 타일맵 (0x9800 또는 0x9C00, 32x32 타일 = 256x256 픽셀) 렌더링 */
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

            /* GBC 모드일 경우 VRAM Bank 1에서 타일 속성(팔레트, 뱅크, 상하좌우 반전) 읽기 */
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

/* 디버거 창 내부 전체 UI 렌더링 */
static void DrawDebugContents(HDC hdc) {
    HFONT hFont = (HFONT)GetStockObject(ANSI_FIXED_FONT);
    HFONT hOldFont = (HFONT)SelectObject(hdc, hFont);
    SetBkMode(hdc, TRANSPARENT);

    char buf[256];
    int y = 50;
    int lineH = 18;

    /* 1. 좌측: CPU 레지스터 */
    TextOutA(hdc, 15, y, "=== CPU Registers ===", 21); y += lineH;
    snprintf(buf, sizeof(buf), "AF: %02X%02X   BC: %02X%02X", a, f, b, c);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;

    snprintf(buf, sizeof(buf), "DE: %02X%02X   HL: %02X%02X", d, e, h, l);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;

    snprintf(buf, sizeof(buf), "PC: %04X   SP: %04X", pc, sp);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;

    snprintf(buf, sizeof(buf), "Z=%d N=%d H=%d C=%d | IME=%d",
        (f & 0x80) ? 1 : 0, (f & 0x40) ? 1 : 0,
        (f & 0x20) ? 1 : 0, (f & 0x10) ? 1 : 0, IME ? 1 : 0);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH + 6;

    snprintf(buf, sizeof(buf), "Op [PC]: %02X %02X %02X",
        readM(pc), readM((uint16_t)(pc + 1)), readM((uint16_t)(pc + 2)));
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH + 12;

    /* 2. 좌측: PPU & I/O 상태 */
    TextOutA(hdc, 15, y, "=== PPU & Memory ===", 20); y += lineH;
    snprintf(buf, sizeof(buf), "LCDC(FF40): %02X  STAT(FF41): %02X",
        RAM[0][0xFF40], RAM[0][0xFF41]);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;

    snprintf(buf, sizeof(buf), "SCY (FF42): %02X  SCX (FF43): %02X",
        RAM[0][0xFF42], RAM[0][0xFF43]);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;

    snprintf(buf, sizeof(buf), "LY  (FF44): %02X  LYC (FF45): %02X",
        RAM[0][0xFF44], RAM[0][0xFF45]);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;

    snprintf(buf, sizeof(buf), "IE  (FFFF): %02X  IF  (FF0F): %02X",
        RAM[0][0xFFFF], RAM[0][0xFF0F]);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH;

    snprintf(buf, sizeof(buf), "ROM Bank: %d   RAM Bank: %d", CurROMBank, CurRAMBank);
    TextOutA(hdc, 15, y, buf, (int)strlen(buf)); y += lineH + 12;

    /* GBC 팔레트 미리보기 색상 견본 (8개 팔레트 x 4색) */
    if (GBM == 1) {
        TextOutA(hdc, 15, y, "=== GBC BG Palettes (0~7) ===", 29); y += lineH + 2;
        for (int p = 0; p < 8; p++) {
            for (int cIdx = 0; cIdx < 4; cIdx++) {
                uint16_t bgr = bgp[p][cIdx] & 0x7FFF;
                COLORREF rgb = RGB((bgr & 0x1F) * 8, ((bgr >> 5) & 0x1F) * 8, ((bgr >> 10) & 0x1F) * 8);
                HBRUSH br = CreateSolidBrush(rgb);
                RECT cell = { 15 + p * 34 + cIdx * 7, y, 15 + p * 34 + cIdx * 7 + 7, y + 14 };
                FillRect(hdc, &cell, br);
                DeleteObject(br);
            }
        }
    }

    SetStretchBltMode(hdc, COLORONCOLOR);
    HBRUSH hNullBrush = (HBRUSH)GetStockObject(NULL_BRUSH);
    HBRUSH hOldBrush = (HBRUSH)SelectObject(hdc, hNullBrush);

    /* 3. 중앙: VRAM 타일 패턴 뷰어 (2배 확대: 256 x 384) */
    int tileViewerX = 305;
    int tileViewerY = 48;
    snprintf(buf, sizeof(buf), "VRAM Tiles [Bank %d | %s]",
        (GBM == 1) ? g_viewVramBank : 0,
        (g_viewPalIdx < 0) ? "DMG" : "GBC Pal");
    TextOutA(hdc, tileViewerX, 28, buf, (int)strlen(buf));

    RenderVramTiles();
    StretchDIBits(hdc, tileViewerX, tileViewerY, 256, 384,
        0, 0, 128, 192, vramTileBuf, &bmiVram, DIB_RGB_COLORS, SRCCOPY);
    Rectangle(hdc, tileViewerX - 1, tileViewerY - 1, tileViewerX + 257, tileViewerY + 385);

    /* 4. 우측: 전체 배경(BG) 타일맵 뷰어 (256 x 256) + 카메라 뷰포트 표시 */
    int mapViewerX = 580;
    int mapViewerY = 48;
    uint16_t activeMapBase = 0x9800;
    RenderBgTileMap(&activeMapBase);

    snprintf(buf, sizeof(buf), "BG Tile Map (0x%04X - 256x256)", activeMapBase);
    TextOutA(hdc, mapViewerX, 28, buf, (int)strlen(buf));

    StretchDIBits(hdc, mapViewerX, mapViewerY, 256, 256,
        0, 0, 256, 256, bgMapBuf, &bmiBgMap, DIB_RGB_COLORS, SRCCOPY);
    Rectangle(hdc, mapViewerX - 1, mapViewerY - 1, mapViewerX + 257, mapViewerY + 257);

    /* 현재 LCD 화면(160x144)이 비추는 스크롤 영역을 빨간색 사각형으로 표시 (랩어라운드 포함) */
    HPEN hRedPen = CreatePen(PS_SOLID, 1, RGB(255, 40, 40));
    HPEN hOldPen = (HPEN)SelectObject(hdc, hRedPen);

    int scx = RAM[0][0xFF43];
    int scy = RAM[0][0xFF42];
    int right = (scx + 160) & 255;
    int bottom = (scy + 144) & 255;

    /* 상단/하단 수평선 */
    if (scx + 160 <= 256) {
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + scx + 160, mapViewerY + scy);
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + bottom, NULL);
        LineTo(hdc, mapViewerX + scx + 160, mapViewerY + bottom);
    }
    else {
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + 256, mapViewerY + scy);
        MoveToEx(hdc, mapViewerX, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + scy);

        MoveToEx(hdc, mapViewerX + scx, mapViewerY + bottom, NULL);
        LineTo(hdc, mapViewerX + 256, mapViewerY + bottom);
        MoveToEx(hdc, mapViewerX, mapViewerY + bottom, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + bottom);
    }

    /* 좌측/우측 수직선 */
    if (scy + 144 <= 256) {
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + scx, mapViewerY + scy + 144);
        MoveToEx(hdc, mapViewerX + right, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + scy + 144);
    }
    else {
        MoveToEx(hdc, mapViewerX + scx, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + scx, mapViewerY + 256);
        MoveToEx(hdc, mapViewerX + scx, mapViewerY, NULL);
        LineTo(hdc, mapViewerX + scx, mapViewerY + bottom);
        MoveToEx(hdc, mapViewerX + right, mapViewerY + scy, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + 256);
        MoveToEx(hdc, mapViewerX + right, mapViewerY, NULL);
        LineTo(hdc, mapViewerX + right, mapViewerY + bottom);
    }
    TextOutA(hdc, mapViewerX, mapViewerY + 266, "* 빨간 테두리: 현재 화면 카메라(SCX, SCY)", 41);
    SelectObject(hdc, hOldPen);
    DeleteObject(hRedPen);
    SelectObject(hdc, hOldBrush);
    SelectObject(hdc, hOldFont);
}
/* 디버거 윈도우 프로시저 */
static LRESULT CALLBACK DebugWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_hBtnPause = CreateWindowA("BUTTON", "Pause", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            15, 10, 75, 25, hwnd, (HMENU)IDC_BTN_PAUSE, NULL, NULL);
        g_hBtnStep = CreateWindowA("BUTTON", "Step (1 Op)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            95, 10, 90, 25, hwnd, (HMENU)IDC_BTN_STEP, NULL, NULL);
        CreateWindowA("BUTTON", "Refresh", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            190, 10, 70, 25, hwnd, (HMENU)IDC_BTN_REFRESH, NULL, NULL);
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
        0, "BasicBoyDebuggerWnd", "CPU Debugger, VRAM Tiles & BG Map Viewer",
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