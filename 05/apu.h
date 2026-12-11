#ifndef APU_H
#define APU_H

#include <stdint.h>
#include <stdbool.h>

/* 사운드 활성화 전역 플래그 */
extern bool SoundEnabled;

/* 사운드 엔진 초기화 및 종료 (Win32 waveOut) */
void InitSound(void);
void CloseSound(void);
void audio_init(void);

/* CPU 메모리 맵(0xFF10 ~ 0xFF3F) 연동 함수 */
uint8_t audio_read(uint16_t addr);
void    audio_write(uint16_t addr, uint8_t val);

/* 매 프레임(V-Blank)마다 호출되어 오디오 버퍼를 생성·전송하는 함수 */
void updatesnd(void);

#endif /* APU_H */
