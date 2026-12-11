#include "apu.h"
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <string.h>

#pragma comment(lib, "winmm.lib")

/* =========================================================================
 * 오디오 상수 정의 (44.1kHz, 16-bit Stereo, 60FPS 기준 735 샘플/프레임)
 * ========================================================================= */
#define AUDIO_SAMPLE_RATE       44100
#define AUDIO_SAMPLE_RATE_F     44100.0f
#define DMG_CLOCK_FREQ          4194304.0f

#define AUDIO_SAMPLES           735
#define AUDIO_NSAMPLES          (AUDIO_SAMPLES * 2)     /* 스테레오 L/R 인터리브 */
#define BUFFER_BYTES            (AUDIO_SAMPLES * 4)     /* 16-bit(2B) * 2ch = 2940 바이트 */
#define NUM_WAVE_BUFFERS        6                       /* 지연 최소화 및 끊김 방지용 링 버퍼 수 */

#define AUDIO_MEM_SIZE          0x30                    /* 0xFF10 ~ 0xFF3F */
#define AUDIO_ADDR_COMP         0xFF10

/* =========================================================================
 * 채널 내부 상태 구조체 (MiniGB APU 구조)
 * ========================================================================= */
typedef struct {
    int   load;
    bool  enabled;
    float counter;
    float inc;
} ChanLenCtr;

typedef struct {
    int   step_val;
    bool  up;
    float counter;
    float inc;
} ChanVolEnv;

typedef struct {
    int   freq;
    int   rate;
    bool  up;
    int   shift;
    float counter;
    float inc;
} ChanFreqSweep;

typedef struct {
    bool  enabled;
    bool  powered;
    int   on_left;
    int   on_right;
    bool  muted;

    int   volume;
    int   volume_init;

    int   freq;
    float freq_counter;
    float freq_inc;

    int   val;

    ChanLenCtr    len_ctr;
    ChanVolEnv    env;
    ChanFreqSweep sweep;

    /* Square 채널용 */
    uint8_t duty;
    int     duty_counter;

    /* Noise 채널용 (LFSR) */
    uint16_t lfsr_reg;
    bool     lfsr_wide;
    int      lfsr_div;

    /* Wave 채널용 */
    int   sample;

    /* High-Pass 필터 커패시터 */
    float capacitor;
} AudioChan;

/* =========================================================================
 * 모듈 전역 상태 및 Win32 waveOut 링 버퍼
 * ========================================================================= */
bool SoundEnabled = true;

static HWAVEOUT hWaveOut = NULL;
static WAVEHDR  waveHeaders[NUM_WAVE_BUFFERS];
static int16_t  waveBuffers[NUM_WAVE_BUFFERS][AUDIO_NSAMPLES];
static int      curBufIdx = 0;

static float    MixBuffer[AUDIO_NSAMPLES];
static float    LpOutL = 0.0f;
static float    LpOutR = 0.0f;

static uint8_t   audio_mem[AUDIO_MEM_SIZE];
static AudioChan chans[4];
static float     vol_l = 1.0f;
static float     vol_r = 1.0f;

/* 룩업 테이블 */
static const uint8_t DutyLookup[4]   = { 0x10, 0x30, 0x3C, 0xCF };
static const int     NoiseDivisor[8] = { 8, 16, 32, 48, 64, 80, 96, 112 };
static const float   WaveDiff[4]     = { 0.0f, 7.5f, 3.75f, 1.5f };
static const uint8_t OrTab[23] = {
    0x80, 0x3F, 0x00, 0xFF, 0xBF,
    0xFF, 0x3F, 0x00, 0xFF, 0xBF,
    0x7F, 0xFF, 0x9F, 0xFF, 0xBF,
    0xFF, 0xFF, 0x00, 0x00, 0xBF,
    0x00, 0x00, 0x70
};

/* =========================================================================
 * APU 내부 DSP 및 채널 업데이트 함수
 * ========================================================================= */
static inline float hipass(AudioChan* c, float sample) {
    float outVal = sample - c->capacitor;
    c->capacitor = sample - outVal * 0.996f;
    return outVal;
}

static inline void set_note_freq(AudioChan* c, float freq) {
    c->freq_inc = freq / AUDIO_SAMPLE_RATE_F;
}

static void chan_enable(int i, bool enable) {
    chans[i].enabled = enable;
    uint8_t val = audio_mem[0xFF26 - AUDIO_ADDR_COMP] & 0x80;
    if (chans[3].enabled) val |= 0x08;
    if (chans[2].enabled) val |= 0x04;
    if (chans[1].enabled) val |= 0x02;
    if (chans[0].enabled) val |= 0x01;
    audio_mem[0xFF26 - AUDIO_ADDR_COMP] = val;
}

static void update_env(AudioChan* c) {
    c->env.counter += c->env.inc;
    while (c->env.counter > 1.0f) {
        if (c->env.step_val != 0) {
            c->volume += c->env.up ? 1 : -1;
            if (c->volume <= 0 || c->volume >= 15) {
                c->env.inc = 0.0f;
            }
            if (c->volume < 0)  c->volume = 0;
            if (c->volume > 15) c->volume = 15;
        }
        c->env.counter -= 1.0f;
    }
}

static void update_len(int chIdx) {
    AudioChan* c = &chans[chIdx];
    if (c->len_ctr.enabled) {
        c->len_ctr.counter += c->len_ctr.inc;
        if (c->len_ctr.counter > 1.0f) {
            chan_enable(chIdx, false);
            c->len_ctr.counter = 0.0f;
        }
    }
}

static bool update_freq(AudioChan* c, float* pos) {
    float inc = c->freq_inc - *pos;
    c->freq_counter += inc;
    if (c->freq_counter > 1.0f) {
        *pos = c->freq_inc - (c->freq_counter - 1.0f);
        c->freq_counter = 0.0f;
        return true;
    } else {
        *pos = c->freq_inc;
        return false;
    }
}

static void update_sweep(AudioChan* c) {
    c->sweep.counter += c->sweep.inc;
    while (c->sweep.counter > 1.0f) {
        if (c->sweep.shift != 0) {
            int inc = c->sweep.freq >> c->sweep.shift;
            if (!c->sweep.up) inc = -inc;

            c->freq += inc;
            if (c->freq < 0 || c->freq > 2047) {
                c->enabled = false;
            } else {
                int denom = (2048 - c->freq) * 32;
                if (denom > 0) {
                    set_note_freq(c, DMG_CLOCK_FREQ / (float)denom);
                    c->freq_inc *= 8.0f;
                }
            }
        } else if (c->sweep.rate != 0) {
            c->enabled = false;
        }
        c->sweep.counter -= 1.0f;
    }
}

/* Channel 1 & 2: 구형파(Square Wave) 합성 */
static void update_square(int chIdx) {
    AudioChan* c = &chans[chIdx];
    if (!c->powered) return;

    int denom = (2048 - c->freq) * 32;
    if (denom <= 0) return;

    set_note_freq(c, DMG_CLOCK_FREQ / (float)denom);
    c->freq_inc *= 8.0f;
    if (c->freq_inc <= 0.0f) return;

    for (int i = 0; i < AUDIO_NSAMPLES; i += 2) {
        update_len(chIdx);

        if (c->enabled) {
            update_env(c);
            if (chIdx == 0) update_sweep(c);

            if (c->enabled && c->freq_inc > 0.0f) {
                float pos = 0.0f;
                float prev_pos = 0.0f;
                float sample = 0.0f;

                while (update_freq(c, &pos)) {
                    c->duty_counter = (c->duty_counter + 1) & 7;
                    sample += ((pos - prev_pos) / c->freq_inc) * (float)c->val;
                    c->val = (c->duty & (1 << c->duty_counter)) ? 1 : -1;
                    prev_pos = pos;
                }

                sample += ((pos - prev_pos) / c->freq_inc) * (float)c->val;
                sample = hipass(c, sample * ((float)c->volume / 15.0f));

                if (!c->muted) {
                    if (c->on_left)  MixBuffer[i]     += sample * 0.45f * vol_l;
                    if (c->on_right) MixBuffer[i + 1] += sample * 0.45f * vol_r;
                }
            }
        }
    }
}

/* Channel 3: 커스텀 4-bit 웨이브 테이블 합성 */
static int wave_sample(int pos, int volume) {
    uint8_t s = audio_mem[(0xFF30 + (pos / 2)) - AUDIO_ADDR_COMP];
    if (pos & 1) s = s & 0x0F;
    else         s = (s >> 4) & 0x0F;

    if (volume > 0) return s >> (volume - 1);
    return 0;
}

static void update_wave(void) {
    AudioChan* c = &chans[2];
    if (!c->powered) return;

    int denom = (2048 - c->freq) * 32;
    if (denom <= 0) return;

    set_note_freq(c, DMG_CLOCK_FREQ / (float)denom);
    c->freq_inc *= 16.0f;
    if (c->freq_inc <= 0.0f) return;

    for (int i = 0; i < AUDIO_NSAMPLES; i += 2) {
        update_len(2);

        if (c->enabled) {
            float pos = 0.0f;
            float prev_pos = 0.0f;
            float sample = 0.0f;

            c->sample = wave_sample(c->val, c->volume);

            while (update_freq(c, &pos)) {
                c->val = (c->val + 1) & 31;
                sample += ((pos - prev_pos) / c->freq_inc) * (float)c->sample;
                c->sample = wave_sample(c->val, c->volume);
                prev_pos = pos;
            }

            sample += ((pos - prev_pos) / c->freq_inc) * (float)c->sample;

            if (c->volume > 0) {
                sample = hipass(c, ((float)sample - WaveDiff[c->volume]) / 7.5f);
                if (!c->muted) {
                    if (c->on_left)  MixBuffer[i]     += sample * 0.25f * vol_l;
                    if (c->on_right) MixBuffer[i + 1] += sample * 0.25f * vol_r;
                }
            }
        }
    }
}

/* Channel 4: LFSR 의사 난수 노이즈 합성 */
static void update_noise(void) {
    AudioChan* c = &chans[3];
    if (!c->powered) return;

    if (c->freq >= 14) {
        c->enabled = false;
        return;
    }

    double denom = (double)NoiseDivisor[c->lfsr_div] * (double)(1 << c->freq);
    if (denom <= 0.0) return;

    set_note_freq(c, (float)(4194304.0 / denom));
    if (c->freq_inc <= 0.0f) return;

    for (int i = 0; i < AUDIO_NSAMPLES; i += 2) {
        update_len(3);

        if (c->enabled) {
            update_env(c);

            float pos = 0.0f;
            float prev_pos = 0.0f;
            float sample = 0.0f;

            while (update_freq(c, &pos)) {
                uint16_t lsb = (c->val == 1) ? 1 : 0;
                c->lfsr_reg = (uint16_t)((c->lfsr_reg << 1) | lsb);

                int bitA, bitB;
                if (c->lfsr_wide) {
                    bitA = (c->lfsr_reg >> 14) & 1;
                    bitB = (c->lfsr_reg >> 13) & 1;
                } else {
                    bitA = (c->lfsr_reg >> 6) & 1;
                    bitB = (c->lfsr_reg >> 5) & 1;
                }

                c->val = ((bitA ^ bitB) == 0) ? 1 : -1;
                sample += ((pos - prev_pos) / c->freq_inc) * (float)c->val;
                prev_pos = pos;
            }

            sample += ((pos - prev_pos) / c->freq_inc) * (float)c->val;
            sample = hipass(c, sample * ((float)c->volume / 15.0f));

           if (!c->muted) {
if (c->on_left)  MixBuffer[i]     += sample * 0.25f * vol_l;
if (c->on_right) MixBuffer[i + 1] += sample * 0.25f * vol_r;
}
}
}
}
/* 채널 트리거(노트 시작) 처리 */
static void chan_trigger(int i) {
chan_enable(i, true);
chans[i].volume = chans[i].volume_init;
/* Volume Envelope 초기화 */
uint8_t val = audio_mem[(0xFF12 + (i * 5)) - AUDIO_ADDR_COMP];
chans[i].env.step_val = val & 0x07;
chans[i].env.up       = (val & 0x08) != 0;
if (chans[i].env.step_val != 0)
chans[i].env.inc = (64.0f / (float)chans[i].env.step_val) / AUDIO_SAMPLE_RATE_F;
else
chans[i].env.inc = 8.0f / AUDIO_SAMPLE_RATE_F;
chans[i].env.counter = 0.0f;
/* Freq Sweep 초기화 (Channel 1 전용) */
if (i == 0) {
val = audio_mem[0xFF10 - AUDIO_ADDR_COMP];
chans[0].sweep.freq  = chans[0].freq;
chans[0].sweep.rate  = (val >> 4) & 0x07;
chans[0].sweep.up    = (val & 0x08) == 0;
chans[0].sweep.shift = val & 0x07;
if (chans[0].sweep.rate != 0)
chans[0].sweep.inc = (128.0f / (float)chans[0].sweep.rate) / AUDIO_SAMPLE_RATE_F;
else
chans[0].sweep.inc = 0.0f;
chans[0].sweep.counter = 1.000001f;
}
int len_max = 64;
if (i == 2) {
len_max = 256;
chans[2].val = 0;
} else if (i == 3) {
chans[3].lfsr_reg = 0xFFFF;
chans[3].val = -1;
}
int diff = len_max - chans[i].len_ctr.load;
if (diff > 0) chans[i].len_ctr.inc = (256.0f / (float)diff) / AUDIO_SAMPLE_RATE_F;
else          chans[i].len_ctr.inc = 256.0f / AUDIO_SAMPLE_RATE_F;
chans[i].len_ctr.counter = 0.0f;
}
/* =========================================================================
? APU 초기화 및 하드웨어 레지스터 읽기/쓰기
? ========================================================================= */
void audio_init(void) {
memset(chans, 0, sizeof(chans));
memset(audio_mem, 0, sizeof(audio_mem));
chans[0].val = -1;
chans[1].val = -1;static const uint8_t regsInit[23] = {
0x80, 0xBF, 0xF3, 0xFF, 0x3F,
0xFF, 0x3F, 0x00, 0xFF, 0x3F,
0x7F, 0xFF, 0x9F, 0xFF, 0x3F,
0xFF, 0xFF, 0x00, 0x00, 0x3F,
0x77, 0xF3, 0xF1
};
for (int i = 0; i < 23; i++) {
audio_write((uint16_t)(0xFF10 + i), regsInit[i]);
}static const uint8_t waveInit[16] = {
0xAC, 0xDD, 0xDA, 0x48, 0x36, 0x02, 0xCF, 0x16,
0x2C, 0x04, 0xE5, 0x2C, 0xAC, 0xDD, 0xDA, 0x48
};
for (int i = 0; i < 16; i++) {
audio_write((uint16_t)(0xFF30 + i), waveInit[i]);
}
}
uint8_t audio_read(uint16_t addr) {
if (addr < 0xFF10 || addr > 0xFF3F) return 0xFF;
if (addr > 0xFF26) return audio_mem[addr - AUDIO_ADDR_COMP];
return audio_mem[addr - AUDIO_ADDR_COMP] | OrTab[addr - 0xFF10];
}
void audio_write(uint16_t addr, uint8_t val) {
if (addr < 0xFF10 || addr > 0xFF3F) return;
int i = (addr - 0xFF10) / 5;
audio_mem[addr - AUDIO_ADDR_COMP] = val;
switch (addr) {
case 0xFF12: case 0xFF17: case 0xFF21:
chans[i].volume_init = (val >> 4) & 0x0F;
chans[i].powered     = (val >> 3) != 0;
if (!chans[i].powered) {
chan_enable(i, false);
} else if (chans[i].enabled) {
chans[i].volume       = chans[i].volume_init;
chans[i].env.step_val = val & 0x07;
}
break;
case 0xFF1C:
chans[i].volume_init = (val >> 5) & 0x03;
chans[i].volume      = chans[i].volume_init;
break;
case 0xFF11: case 0xFF16: case 0xFF20:
chans[i].len_ctr.load = val & 0x3F;
chans[i].duty         = DutyLookup[(val >> 6) & 0x03];
break;
case 0xFF1B:
chans[i].len_ctr.load = val;
break;
case 0xFF13: case 0xFF18: case 0xFF1D:
chans[i].freq = (chans[i].freq & 0xFF00) | val;
break;
case 0xFF1A:
chans[i].powered = (val & 0x80) != 0;
if (!chans[i].powered) chan_enable(i, false);
break;
case 0xFF14: case 0xFF19: case 0xFF1E:
chans[i].freq            = (chans[i].freq & 0x00FF) | ((val & 0x07) << 8);
chans[i].len_ctr.enabled = (val & 0x40) != 0;
if (val & 0x80) chan_trigger(i);
break;
case 0xFF23:
chans[i].len_ctr.enabled = (val & 0x40) != 0;
if (val & 0x80) chan_trigger(i);
break;
case 0xFF22:
chans[3].freq      = (val >> 4) & 0x0F;
chans[3].lfsr_wide = (val & 0x08) == 0;
chans[3].lfsr_div  = val & 0x07;
break;
case 0xFF24:
vol_l = (float)((val >> 4) & 0x07) / 7.0f;
vol_r = (float)(val & 0x07) / 7.0f;
break;
case 0xFF25:
for (int ch = 0; ch < 4; ch++) {
chans[ch].on_left  = (val >> (4 + ch)) & 1;
chans[ch].on_right = (val >> ch) & 1;
}
break;
case 0xFF26:
SoundEnabled = (val & 0x80) != 0;
if (!SoundEnabled) {
for (int ch = 0; ch < 4; ch++) chan_enable(ch, false);
}
break;
}
}
/* =========================================================================
? Win32 waveOut 초기화 / 스트리밍 / 종료
? ========================================================================= */
void InitSound(void) {
if (hWaveOut != NULL) CloseSound();WAVEFORMATEX wfx;
ZeroMemory(&wfx, sizeof(wfx));
wfx.wFormatTag      = WAVE_FORMAT_PCM;
wfx.nChannels       = 2;
wfx.nSamplesPerSec  = AUDIO_SAMPLE_RATE;
wfx.wBitsPerSample  = 16;
wfx.nBlockAlign     = (wfx.nChannels * wfx.wBitsPerSample) / 8;
wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;if (waveOutOpen(&hWaveOut, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
hWaveOut = NULL;
return;
}ZeroMemory(waveHeaders, sizeof(waveHeaders));
ZeroMemory(waveBuffers, sizeof(waveBuffers));for (int i = 0; i < NUM_WAVE_BUFFERS; i++) {
waveHeaders[i].lpData         = (LPSTR)waveBuffers[i];
waveHeaders[i].dwBufferLength = BUFFER_BYTES;
waveOutPrepareHeader(hWaveOut, &waveHeaders[i], sizeof(WAVEHDR));
}curBufIdx = 0;
LpOutL = 0.0f;
LpOutR = 0.0f;
SoundEnabled = true;
audio_init();
}
void CloseSound(void) {
if (hWaveOut != NULL) {
waveOutReset(hWaveOut);
for (int i = 0; i < NUM_WAVE_BUFFERS; i++) {
if (waveHeaders[i].dwFlags & WHDR_PREPARED) {
waveOutUnprepareHeader(hWaveOut, &waveHeaders[i], sizeof(WAVEHDR));
}
}
waveOutClose(hWaveOut);
hWaveOut = NULL;
}
}
void updatesnd(void) {
if (hWaveOut == NULL) return;
WAVEHDR* hdr = &waveHeaders[curBufIdx];
/* 현재 버퍼가 아직 재생 중(큐가 가득 참)이면 지연 방지를 위해 스킵 */
if (hdr->dwFlags & WHDR_INQUEUE) {
return;
}
memset(MixBuffer, 0, sizeof(MixBuffer));
if (SoundEnabled) {
update_square(0);
update_square(1);
update_wave();
update_noise();
}
/* 1차 로우패스 필터 + 소프트 클리핑 -> 16-bit PCM 버퍼 기록 */
int16_t* pcm = waveBuffers[curBufIdx];
for (int i = 0; i < AUDIO_NSAMPLES; i += 2) {
LpOutL += 0.45f * (MixBuffer[i]     - LpOutL);
LpOutR += 0.45f * (MixBuffer[i + 1] - LpOutR);
float sL = LpOutL * 1.4f;
sL = sL / (1.0f + fabsf(sL));
float sR = LpOutR * 1.4f;
sR = sR / (1.0f + fabsf(sR));
pcm[i]     = (int16_t)(sL * 32000.0f);
pcm[i + 1] = (int16_t)(sR * 32000.0f);
}
waveOutWrite(hWaveOut, hdr, sizeof(WAVEHDR));
curBufIdx = (curBufIdx + 1) % NUM_WAVE_BUFFERS;
}