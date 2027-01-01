/*
 * Windows audio output (waveOut) for the mixer in audio.c.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdint.h>
#include <string.h>

#include "plat.h"

enum { NB = 4, FR = 882 };

/* Runs on the mixer's thread and keeps four 20 ms buffers queued for as long
 * as the program lives. Returns 0 only when there is no device. */
int plat_audio_run(void (*fill)(int16_t *out, int frames)) {
    static int16_t buf[NB][FR * 2];
    static WAVEHDR hdr[NB];
    HWAVEOUT h = NULL;
    WAVEFORMATEX wf; memset(&wf, 0, sizeof wf);
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 44100;
    wf.wBitsPerSample = 16; wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 44100 * 4;
    if (waveOutOpen(&h, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return 0;
    for (int i = 0; i < NB; i++) {
        hdr[i].lpData = (LPSTR)buf[i]; hdr[i].dwBufferLength = sizeof buf[i];
        waveOutPrepareHeader(h, &hdr[i], sizeof hdr[i]);
        hdr[i].dwFlags |= WHDR_DONE;
    }
    for (;;) {
        int did = 0;
        for (int i = 0; i < NB; i++) {
            if (hdr[i].dwFlags & WHDR_DONE) {
                fill(buf[i], FR);
                hdr[i].dwFlags &= ~WHDR_DONE;
                waveOutWrite(h, &hdr[i], sizeof hdr[i]);
                did = 1;
            }
        }
        if (!did) Sleep(2);
    }
}
