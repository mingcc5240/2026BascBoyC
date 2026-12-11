#ifndef DEBUG_H
#define DEBUG_H

#include <windows.h>
#include <stdbool.h>

/* 디버거 일시정지 플래그 (true이면 메인 루프가 자동 실행을 멈춤) */
extern bool g_debugPaused;

/* 디버그 창 열기 / 닫기 / 화면 갱신 */
void OpenDebugWindow(HINSTANCE hInst, HWND hParent);
void CloseDebugWindow(void);
void UpdateDebugWindow(void);
bool IsDebugWindowOpen(void);

#endif /* DEBUG_H */