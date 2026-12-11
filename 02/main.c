#include <stdio.h>
#include "mem.h"
#include "cpu.h"

/* 아직 작성하지 않은 PPU/APU 더미 함수 */
void ccolid2(uint8_t col, int target) { (void)col; (void)target; }
void audio_write(uint16_t addr, uint8_t val) { (void)addr; (void)val; }

int main(void) {
    InitCPU();
    initCI();
    reset();

    /* 0x0100번지부터 직접 어셈블리 기계어 코드 주입 */
    ROM[0][0x0100] = 0x3E; /* LD A, 10 */
    ROM[0][0x0101] = 10;
    ROM[0][0x0102] = 0xC6; /* ADD A, 25 */
    ROM[0][0x0103] = 25;
    ROM[0][0x0104] = 0xFE; /* CP 35 (A와 35를 비교 -> 같으므로 Z 플래그가 1이 됨) */
    ROM[0][0x0105] = 35;

    for (int step = 1; step <= 3; step++) {
        RunCycles2();
        printf("Step %d | PC: 0x%04X | A: %2d | Z-Flag: %d | Clocks: %d\n",
            step, pc, a, (f & 0x80) ? 1 : 0, Clcount);
    }
    return 0;
}