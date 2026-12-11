#ifndef MEM_H
#define MEM_H

#include <stdint.h>
#include <stdbool.h>

/* 카트리지 헤더 정보 구조체 (0x0100 ~ 0x014F) */
typedef struct {
    uint8_t  nintendo_logo[48];
    char     title[17];         /* 16바이트 제목 + 널 문자('\0') */
    uint8_t  gbc_flag;          /* 0x0143: 0x80=겸용, 0xC0=GBC전용 */
    uint8_t  new_licensee[2];
    uint8_t  sgb_flag;
    uint8_t  cart_type;         /* 0x0147: MBC 종류 */
    uint8_t  rom_size_code;     /* 0x0148: ROM 크기 코드 */
    uint8_t  ram_size_code;     /* 0x0149: RAM 크기 코드 */
    uint8_t  dest_code;
    uint8_t  old_licensee;
    uint8_t  mask_rom_ver;
    uint8_t  header_checksum;
    uint8_t  global_checksum[2];
} CartInfo;

/* 전역 메모리 및 에뮬레이터 상태 변수 (타 모듈 공유용) */
extern CartInfo rominfo;
extern uint8_t  ROM[129][16384];    /* 최대 2MB (128뱅크 * 16KB) */
extern uint8_t  RAM[8][65536];      /* 0x8000~0xFFFF 및 GBC 뱅크(0~7) */
extern uint8_t  bRam[16][8192];     /* 카트리지 배터리 백업 SRAM */

extern int      GBM;                /* 0: 흑백(DMG), 1: 컬러(GBC) */
extern bool     TGBC;               /* GBC 에뮬레이션 활성화 여부 */

extern int      CurROMBank;
extern int      CurRAMBank;
extern int      vRamB;              /* GBC 현재 VRAM 뱅크 (0~1) */
extern int      wRamB;              /* GBC 현재 WRAM 뱅크 (1~7) */

extern uint8_t  joyval1;            /* 방향키 입력 상태 */
extern uint8_t  joyval2;            /* 버튼(A, B, Select, Start) 입력 상태 */

/* GBC 컬러 팔레트 및 HDMA 상태 */
extern uint16_t bgp[8][4];          /* GBC 배경 팔레트 (8개 팔레트 x 4색) */
extern uint16_t objp[8][4];         /* GBC 스프라이트 팔레트 */
extern bool     Hdma;
extern int      hdmaS;
extern int      hdmaD;
extern int      Hdmal;

/* 메모리 초기화 및 ROM 파일 입출력 함수 */
void    initCI(void);
bool    LoadRomFile(const char* filepath);
void    rdRam(void);
void    wrRam(void);

/* CPU 및 하드웨어 메모리 읽기/쓰기 인터페이스 */
uint8_t readM(uint16_t addr);
void    WriteM(uint16_t addr, uint8_t val);

/* CPU 명령어 인출(Fetch)용 헬퍼 (PC 자동 증가) */
uint8_t pb(void);
uint16_t pw(void);

/* 타 모듈(PPU, APU, CPU)과 연동되는 외부 함수 선언 */
extern void ccolid2(uint8_t col, int target);
extern void audio_write(uint16_t addr, uint8_t val);
extern void SetTimerClock(uint8_t tac_val);
extern uint16_t pc;
extern int smp;
extern int cpuS;

#endif /* MEM_H */

