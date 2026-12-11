#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

#include "mem.h"
#include "cpu.h"
#include "ppu.h"
#include "apu.h"  /* ★ 추가 */
#include "debug.h"

/* 다음 5단계에서 연결할 사운드(APU) 임시 더미 함수 */
//void audio_write(uint16_t addr, uint8_t val) { (void)addr; (void)val; }
//void updatesnd(void) { /* 5단계에서 APU 버퍼 스트리밍 연결 */ }

/* 메뉴 ID 상수 */

#define IDM_EMU_DEBUG       2004
#define IDM_FILE_OPEN       1001
#define IDM_FILE_EXIT       1002
#define IDM_EMU_RESET       2001
#define IDM_EMU_GBC         2002
#define IDM_EMU_LIMITFPS    2003
#define IDM_FILTER_NONE     3001
#define IDM_FILTER_2X       3002
#define IDM_FILTER_3X       3003
#define IDM_ZOOM_2X         4002
#define IDM_ZOOM_3X         4003
#define IDM_ZOOM_4X         4004

/* 에뮬레이션 타이밍 및 윈도우 상태 변수 */
static HWND     g_hwnd = NULL;
static HDC      g_hdc  = NULL;
static int      g_zoom = 4;             /* 기본 4배 확대 (640x576) */
static bool     g_romLoaded = false;

static LARGE_INTEGER g_freq;
static LARGE_INTEGER g_frameStart;
static LARGE_INTEGER g_fpsTimer;

/* 스캔라인 타이밍 추적 변수 (기존 RunCpu2 이식) */
static int32_t  cllc = 455;
static int32_t  Clm0 = 251;
static int32_t  clm3 = 79;

/* 윈도우 크기를 배율(160*zoom x 144*zoom)에 맞게 조절 */
static void ResizeGameWindow(HWND hwnd, int zoom) {
    g_zoom = zoom;
    RECT rc = { 0, 0, 160 * zoom, 144 * zoom };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, TRUE); /* 메뉴 높이 포함 계산 */
    SetWindowPos(hwnd, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOMOVE | SWP_NOZORDER);
}

/* 파일 열기 대화상자를 통해 .gb / .gbc 롬 파일 로드 */
static void OpenRomDialog(HWND hwnd) {
    char filepath[MAX_PATH] = { 0 };
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hwnd;
    ofn.lpstrFilter = "GameBoy Roms (*.gb;*.gbc)\0*.gb;*.gbc\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = filepath;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (GetOpenFileNameA(&ofn)) {
        if (g_romLoaded) wrRam(); /* 이전 게임 세이브 데이터 저장 */

        if (LoadRomFile(filepath)) {
            InitCPU();
            InitPPU();
            reset();
            audio_init(); /* ★ reset() 직후 APU 레지스터 초기화 */
            rdRam(); /* 기존 세이브 파일(.sav)이 있으면 로드 */

            /* 스캔라인 타이밍 초기화 */
            cllc = 455;
            Clm0 = cllc - 204;
            clm3 = cllc - 376;
            Clcount = 0;

            g_romLoaded = true;
            bCpuRun = true;

            char titleBar[128];
            snprintf(titleBar, sizeof(titleBar), "BasicBoyC - %s (%s)",
                     rominfo.title, GBM ? "GBC" : "DMG");
            SetWindowTextA(hwnd, titleBar);

            QueryPerformanceCounter(&g_frameStart);
            QueryPerformanceCounter(&g_fpsTimer);
        } else {
            MessageBoxA(hwnd, "ROM 파일을 읽는 데 실패했습니다.", "오류", MB_ICONERROR);
        }
    }
}

/* =========================================================================
 * 정확히 1프레임(70,224 클록) 분량의 CPU + PPU + 타이머 + 인터럽트 실행
 * ========================================================================= */
static void RunOneFrame(void) {
    if (!g_romLoaded || !bCpuRun) return;

    int lineClocks = 456 + 456 * cpuS; /* GBC 2배속 모드 시 912 클록 */

    while (bCpuRun) {
        /* 1. CPU 1명령어 실행 (Fetch - Decode - Execute) */
        RunCycles2();

        /* 2. 대기 중인 하드웨어 인터럽트 처리 */
        IntReq();

        uint8_t curLCDC = RAM[0][0xFF40];

        /* 3. LCD가 켜져 있을 때(Bit 7 = 1) 스캔라인 상태 머신 진행 */
        if (curLCDC & 0x80) {
            uint8_t curLY = RAM[0][0xFF44];

            /* [Mode 3: Pixel Transfer] 80클록 경과 시 현재 가로줄 렌더링 */
            if ((Clcount > clm3) && (curLY < 144)) {
                clm3 += lineClocks;
                if (!Skipf) {
                    if (GBM) Drawline();
                    else     Drawline4();
                }
                RAM[0][0xFF41] = (RAM[0][0xFF41] & 0xFC) | 3; /* STAT Mode 3 */
            }
            /* [Mode 0: H-Blank] 252클록 경과 시 수평 귀선 진입 */
            else if ((Clcount > Clm0) && (curLY < 144)) {
                Clm0 += lineClocks;
                uint8_t curSTAT = RAM[0][0xFF41] & 0xFC; /* STAT Mode 0 */
                RAM[0][0xFF41] = curSTAT;

                /* GBC H-Blank HDMA 전송 */
                if (Hdma) {
                    for (int i = 0; i < 16; i++) {
                        RAM[vRamB][hdmaD++] = readM((uint16_t)hdmaS++);
                    }
                    Hdmal--;
                    if (Hdmal < 0) {
                        Hdma = false;
                        RAM[0][0xFF55] = 0xFF;
                    } else {
                        RAM[0][0xFF55] = (uint8_t)Hdmal;
                    }
                }

                /* H-Blank STAT 인터럽트 요청 (Bit 3) */
                if (curSTAT & 0x08) {
                    RAM[0][0xFF0F] |= 0x02;
                }
            }
            /* [스캔라인 완료] 456클록 경과 시 다음 줄(LY + 1)로 이동 */
            else if (Clcount > cllc) {
                cllc += lineClocks;
                curLY++;
                if (curLY >= 154) curLY = 0;
                RAM[0][0xFF44] = curLY;

                /* LY == 144: V-Blank 진입 -> 화면 출력 및 사운드 갱신 */
                if (curLY == 144) {
                    RECT rc;
                    GetClientRect(g_hwnd, &rc);
                    DrawScreen(g_hwnd, g_hdc, rc.right - rc.left, rc.bottom - rc.top);
                    updatesnd();
                }

                /* LY == LYC 일치 검사 (STAT Bit 2 & Bit 6 인터럽트) */
                uint8_t curSTAT = RAM[0][0xFF41];
                if (curLY == RAM[0][0xFF45]) {
                    if (curSTAT & 0x40) RAM[0][0xFF0F] |= 0x02;
                    RAM[0][0xFF41] = curSTAT | 0x04;
                } else {
                    RAM[0][0xFF41] = curSTAT & 0xFB;
                }

                /* 다음 줄의 PPU 모드 설정 */
                if (curLY < 144) {
                    RAM[0][0xFF41] = (RAM[0][0xFF41] & 0xFC) | 2; /* Mode 2 (OAM) */
                    if (RAM[0][0xFF41] & 0x20) RAM[0][0xFF0F] |= 0x02;
                } else if (curLY == 144) {
                    RAM[0][0xFF41] = (RAM[0][0xFF41] & 0xFC) | 1; /* Mode 1 (V-Blank) */
                    RAM[0][0xFF0F] |= 0x01;                        /* V-Blank IRQ */
                    if (RAM[0][0xFF41] & 0x10) RAM[0][0xFF0F] |= 0x02;
                }
            }
        }
        /* LCD가 꺼져 있을 때의 클록 진행 */
        else {
            if (Clcount > cllc) {
                cllc += lineClocks;
            }
        }

       

        /* 4. 1프레임 완료 시 루프 탈출 (GBC 2배속 시 140,448 클록) */
        int32_t frameClocks = 70224 + 70224 * cpuS;
        if (Clcount >= frameClocks) {
            Mhz++;
            Clcount -= frameClocks;
            cllc -= frameClocks;
            Clm0 = cllc - (204 + 204 * cpuS);
            clm3 = cllc - (376 + 376 * cpuS);
            break;
        }

    }

    /* 5. 60FPS 속도 제한 (1프레임 = 약 16.67ms 대기) */
    if (lfp) {
        LARGE_INTEGER curEnd;
        double elapsedMs;
        do {
            QueryPerformanceCounter(&curEnd);
            elapsedMs = (double)(curEnd.QuadPart - g_frameStart.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
        } while (elapsedMs < 16.6);
        g_frameStart = curEnd;
    }

    /* 6. 1초마다 타이틀바에 실시간 MHz 및 FPS 표시 */
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double sec = (double)(now.QuadPart - g_fpsTimer.QuadPart) / (double)g_freq.QuadPart;
    if (sec >= 1.0) {
        int32_t frameClocks = 70224 + 70224 * cpuS;
        double mhzVal = ((double)Mhz * frameClocks + Clcount) / sec / 1000000.0;
        //double mhzVal = ((double)Mhz * 70224.0 + Clcount) / sec / 1000000.0;
        int curFps = (int)(FPS / sec);
        char caption[160];
        snprintf(caption, sizeof(caption), "BasicBoyC - %s (%s) | %.2f MHz | %d FPS",
                 rominfo.title, GBM ? "GBC" : "DMG", mhzVal, curFps);
        SetWindowTextA(g_hwnd, caption);

        FPS = 0;
        Mhz = 0;
        g_fpsTimer = now;
    }
}

/* =========================================================================
 * 키보드 입력을 게임보이 조이패드 비트(joyval1, joyval2)로 변환
 * ========================================================================= */
static void HandleKeyInput(WPARAM vk, bool isDown) {
    uint8_t oldState = (uint8_t)((joyval1 << 4) | joyval2);

    if (isDown) {
        switch (vk) {
            case VK_RIGHT:  joyval1 |= 0x01; break; /* Right */
            case VK_LEFT:   joyval1 |= 0x02; break; /* Left */
            case VK_UP:     joyval1 |= 0x04; break; /* Up */
            case VK_DOWN:   joyval1 |= 0x08; break; /* Down */
            case 'Z':       joyval2 |= 0x01; break; /* A Button */
            case 'X':       joyval2 |= 0x02; break; /* B Button */
            case VK_SPACE:  joyval2 |= 0x04; break; /* Select */
            case VK_RETURN: joyval2 |= 0x08; break; /* Start */
        }
    } else {
        switch (vk) {
            case VK_RIGHT:  joyval1 &= ~0x01; break;
            case VK_LEFT:   joyval1 &= ~0x02; break;
            case VK_UP:     joyval1 &= ~0x04; break;
            case VK_DOWN:   joyval1 &= ~0x08; break;
            case 'Z':       joyval2 &= ~0x01; break;
            case 'X':       joyval2 &= ~0x02; break;
            case VK_SPACE:  joyval2 &= ~0x04; break;
            case VK_RETURN: joyval2 &= ~0x08; break;
        }
    }

    uint8_t newState = (uint8_t)((joyval1 << 4) | joyval2);
    if (oldState != newState) {
        RAM[0][0xFF0F] |= 0x10; /* Joypad 인터럽트 요청 (Bit 4) */
    }
}

/* 상단 메뉴바 생성 */
static HMENU CreateMainMenu(void) {
    HMENU hMenuBar  = CreateMenu();
    HMENU hFileMenu = CreatePopupMenu();
    HMENU hEmuMenu  = CreatePopupMenu();
    HMENU hFltMenu  = CreatePopupMenu();
    HMENU hZoomMenu = CreatePopupMenu();

    AppendMenuA(hFileMenu, MF_STRING, IDM_FILE_OPEN, "Open ROM... (Ctrl+O)");
    AppendMenuA(hFileMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hFileMenu, MF_STRING, IDM_FILE_EXIT, "Exit");

    AppendMenuA(hEmuMenu, MF_STRING, IDM_EMU_RESET, "Reset (F5)");
    AppendMenuA(hEmuMenu, MF_STRING | MF_CHECKED, IDM_EMU_GBC, "Emulate GBC");
    AppendMenuA(hEmuMenu, MF_STRING | MF_CHECKED, IDM_EMU_LIMITFPS, "Limit 60 FPS");
    AppendMenuA(hEmuMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hEmuMenu, MF_STRING, IDM_EMU_DEBUG, "View Debug Window (F12)");


    AppendMenuA(hFltMenu, MF_STRING | MF_CHECKED, IDM_FILTER_NONE, "1x Nearest (원본 도트)");
AppendMenuA(hFltMenu, MF_STRING, IDM_FILTER_2X, "Scale2x (심화 필터)");
AppendMenuA(hFltMenu, MF_STRING, IDM_FILTER_3X, "3xBR (심화 고품질 필터)");
AppendMenuA(hZoomMenu, MF_STRING, IDM_ZOOM_2X, "2x (320x288)");
AppendMenuA(hZoomMenu, MF_STRING, IDM_ZOOM_3X, "3x (480x432)");
AppendMenuA(hZoomMenu, MF_STRING | MF_CHECKED, IDM_ZOOM_4X, "4x (640x576)");
AppendMenuA(hMenuBar, MF_POPUP, (UINT_PTR)hFileMenu, "File");
AppendMenuA(hMenuBar, MF_POPUP, (UINT_PTR)hEmuMenu,  "Emulator");
AppendMenuA(hMenuBar, MF_POPUP, (UINT_PTR)hFltMenu,  "Filter");
AppendMenuA(hMenuBar, MF_POPUP, (UINT_PTR)hZoomMenu, "Zoom");
return hMenuBar;
}

/* Win32 메인 윈도우 메시지 프로시저 */
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
switch (msg) {
case WM_COMMAND: {
HMENU hMenu = GetMenu(hwnd);
switch (LOWORD(wParam)) {
case IDM_FILE_OPEN: OpenRomDialog(hwnd); break;
case IDM_FILE_EXIT: PostMessage(hwnd, WM_CLOSE, 0, 0); break;
case IDM_EMU_RESET:
if (g_romLoaded) { initCI(); reset(); audio_init(); /* ★ reset() 직후 APU 레지스터 초기화 */
}
break;
case IDM_EMU_GBC:
TGBC = !TGBC;
CheckMenuItem(hMenu, IDM_EMU_GBC, TGBC ? MF_CHECKED : MF_UNCHECKED);
break;
case IDM_EMU_LIMITFPS:
lfp = !lfp;
CheckMenuItem(hMenu, IDM_EMU_LIMITFPS, lfp ? MF_CHECKED : MF_UNCHECKED);
break;

case IDM_EMU_DEBUG:
    OpenDebugWindow((HINSTANCE)GetWindowLongPtr(hwnd, GWLP_HINSTANCE), hwnd);
    break;

case IDM_FILTER_NONE:
Scale2x = false; Scale3x = false;
CheckMenuItem(hMenu, IDM_FILTER_NONE, MF_CHECKED);
CheckMenuItem(hMenu, IDM_FILTER_2X, MF_UNCHECKED);
CheckMenuItem(hMenu, IDM_FILTER_3X, MF_UNCHECKED);
break;
case IDM_FILTER_2X:
Scale2x = true; Scale3x = false;
CheckMenuItem(hMenu, IDM_FILTER_NONE, MF_UNCHECKED);
CheckMenuItem(hMenu, IDM_FILTER_2X, MF_CHECKED);
CheckMenuItem(hMenu, IDM_FILTER_3X, MF_UNCHECKED);
break;
case IDM_FILTER_3X:
Scale2x = false; Scale3x = true;
CheckMenuItem(hMenu, IDM_FILTER_NONE, MF_UNCHECKED);
CheckMenuItem(hMenu, IDM_FILTER_2X, MF_UNCHECKED);
CheckMenuItem(hMenu, IDM_FILTER_3X, MF_CHECKED);
break;
case IDM_ZOOM_2X: ResizeGameWindow(hwnd, 2); break;
case IDM_ZOOM_3X: ResizeGameWindow(hwnd, 3); break;
case IDM_ZOOM_4X: ResizeGameWindow(hwnd, 4); break;
}
return 0;
}
case WM_KEYDOWN:
if (wParam == 'O' && (GetKeyState(VK_CONTROL) & 0x8000)) {
OpenRomDialog(hwnd);
return 0;
}
if (wParam == VK_F5 && g_romLoaded) {
initCI(); reset(); audio_init();
return 0;
}
if (wParam == VK_F12) {
    OpenDebugWindow((HINSTANCE)GetWindowLongPtr(hwnd, GWLP_HINSTANCE), hwnd);
    return 0;
}

HandleKeyInput(wParam, true);
return 0;
case WM_KEYUP:
HandleKeyInput(wParam, false);
return 0;
case WM_PAINT: {
PAINTSTRUCT ps;
HDC hdc = BeginPaint(hwnd, &ps);
if (!g_romLoaded) {
RECT rc;
GetClientRect(hwnd, &rc);
FillRect(hdc, &rc, (HBRUSH)(COLOR_WINDOW + 1));
DrawTextA(hdc, "메뉴 [File -> Open ROM...] 또는 Ctrl+O 를 눌러 .gb / .gbc 파일을 여세요.",
-1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
} else {
RECT rc;
GetClientRect(hwnd, &rc);
DrawScreen(hwnd, hdc, rc.right - rc.left, rc.bottom - rc.top);
}
EndPaint(hwnd, &ps);
return 0;
}
case WM_DESTROY:
bCpuRun = false;
CloseSound(); /* ★ 오디오 장치 안전 종료 */
if (g_romLoaded) wrRam(); /* 종료 시 세이브 파일 자동 저장 */
if (g_hdc) ReleaseDC(hwnd, g_hdc);
PostQuitMessage(0);
return 0;
}
return DefWindowProcA(hwnd, msg, wParam, lParam);
}
/* 프로그램 진입점 (WinMain) */
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
(void)hPrevInstance;
(void)lpCmdLine;
QueryPerformanceFrequency(&g_freq);
const char CLASS_NAME[] = "BasicBoyCWindow";
WNDCLASSA wc = { 0 };
wc.lpfnWndProc   = WndProc;
wc.hInstance     = hInstance;
wc.lpszClassName = CLASS_NAME;
wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
RegisterClassA(&wc);
RECT rc = { 0, 0, 160 * g_zoom, 144 * g_zoom };
AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, TRUE);
g_hwnd = CreateWindowExA(
0, CLASS_NAME, "BasicBoyC - GameBoy / GBC Emulator (Pure C)",
WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
rc.right - rc.left, rc.bottom - rc.top,
NULL, CreateMainMenu(), hInstance, NULL
);
if (!g_hwnd) return 0;
g_hdc = GetDC(g_hwnd);
InitSound();  /* ★ Win32 waveOut 오디오 장치 열기 */
ShowWindow(g_hwnd, nCmdShow);
/* Non-Blocking 메인 에뮬레이션 루프 (PeekMessage 사용) */
MSG msg = { 0 };
while (msg.message != WM_QUIT) {
    if (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    else if (g_romLoaded && bCpuRun && !g_debugPaused) {
    RunOneFrame();
    /* 디버거 창이 열려 있으면 약 10프레임마다 한 번씩 레지스터와 VRAM 뷰어 갱신 */
    static int dbgTick = 0;
    if (IsDebugWindowOpen() && (++dbgTick >= 10)) {
        dbgTick = 0;
        UpdateDebugWindow();
    }
}
else {
    Sleep(10);
}

//



//

}
return (int)msg.wParam;
}