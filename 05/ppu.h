#ifndef PPU_H
#define PPU_H

#include <windows.h>
#include <stdint.h>
#include <stdbool.h>

/* 화면 출력 및 필터 설정 변수 */
extern uint16_t Vram[144][160];         /* 원본 160x144 16비트 프레임버퍼 */
extern uint16_t Vram2x[288][320];       /* Scale2x 320x288 버퍼 */
extern uint16_t Vram3x[432][480];       /* 3xBR 480x432 버퍼 */

extern bool     bgv;                    /* 배경(BG) 레이어 표시 여부 */
extern bool     wv;                     /* 윈도우(Window) 레이어 표시 여부 */
extern bool     objv;                   /* 스프라이트(OBJ) 레이어 표시 여부 */

extern bool     Scale2x;                /* 심화: Scale2x 필터 활성화 */
extern bool     Scale3x;                /* 심화: 3xBR 필터 활성화 */

extern int      FPS;                    /* 초당 프레임 카운터 */
extern int      fskip;                  /* 프레임 스킵 간격 */
extern int      fmode;                  /* 프레임 스킵 모드 */
extern bool     Skipf;                  /* 현재 프레임 스킵 여부 */
extern bool     lfp;                    /* 60FPS 속도 제한 활성화 여부 */

/* PPU 초기화 및 팔레트 변환 */
void InitPPU(void);
void ccolid2(uint8_t col, int target);

/* 스캔라인 렌더링 (DMG 흑백 / GBC 컬러) */
void Drawline4(void);                   /* 흑백(DMG) 스캔라인 렌더링 */
void Drawline(void);                    /* 컬러(GBC) 스캔라인 렌더링 */

/* Win32 GDI 화면 출력 함수 */
void DrawScreen(HWND hwnd, HDC hdc, int destW, int destH);

/* [심화 학습] 도트 그래픽 업스케일링 필터 */
void ApplyScale2x(void);
void Apply3xBR(void);

#endif /* PPU_H */

