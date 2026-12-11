#ifndef CPU_H
#define CPU_H

#include <stdint.h>
#include <stdbool.h>

/* CPU 8비트 레지스터 및 16비트 포인터 */
extern uint8_t  a, b, c, d, e, h, l, f;
extern uint16_t pc;
extern uint16_t sp;

/* 인터럽트 및 클록 제어 상태 */
extern bool     IME;            /* Interrupt Master Enable */
extern int      ime_stat;       /* EI/DI 지연 처리 상태 */
extern int32_t  Clcount;        /* 현재 프레임 누적 클록 사이클 */
extern int32_t  Mhz;            /* 속도 측정용 프레임 카운터 */

extern bool     bCpuRun;        /* CPU 루프 실행 여부 */
extern bool     utu;            /* 타이머 업데이트 활성화 여부 */
extern int      smp;            /* GBC 배속 전환 준비 플래그 */
extern int      cpuS;           /* GBC 현재 속도 (0: 일반 4MHz, 1: 2배속 8MHz) */

/* 타이머 내부 카운터 */
extern int32_t  tvm;
extern int32_t  m_DividerVariable;
extern int32_t  m_CurrentClockSpeed;
extern int32_t  m_TimerVariable;

/* CPU 초기화 및 리셋 함수 */
void InitCPU(void);
void reset(void);

/* CPU 실행 엔진 (1명령어 실행, 인터럽트 처리, 타이머 갱신) */
void RunCycles2(void);
void IntReq(void);
void utimer(int cycles);
void SetTimerClock(uint8_t tac_val);

#endif /* CPU_H */
