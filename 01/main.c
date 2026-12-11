#include <stdio.h>
#include "mem.h"

/* 아직 작성하지 않은 모듈들의 임시 더미(Dummy) 함수 */
uint16_t pc = 0x0100;
int smp = 0, cpuS = 0;
void ccolid2(uint8_t col, int target) { (void)col; (void)target; }
void audio_write(uint16_t addr, uint8_t val) { (void)addr; (void)val; }
void SetTimerClock(uint8_t tac_val) { (void)tac_val; }

int main(void) {
    if (LoadRomFile("tetris.gb")) {
        printf("=== Cartridge Header Analysis Result ===\n");
        printf("Game Title : %s\n", rominfo.title);
        printf("Mode       : %s\n", GBM ? "Game Boy Color (GBC)" : "Game Boy (DMG)");
        printf("MBC type   : 0x%02X\n", rominfo.cart_type);
        printf("ROM Size   : 0x%02X\n", rominfo.rom_size_code);
        printf("RAM Size   : 0x%02X\n", rominfo.ram_size_code);
    }
    else {
        printf("ROM file loading Error!! Check Rom Path!!\n");
    }
    return 0;
}