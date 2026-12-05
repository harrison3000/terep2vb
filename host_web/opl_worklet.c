/*
 * The sound's own small module (web/opl.wasm), run by the AudioWorklet
 * (web/opl_player.js): the Nuked-OPL3 emulator and nothing else.  The game's
 * module only queues the AdLib writes; the worklet hands them to this chip
 * and asks it for the samples of each render quantum.  No libc: built
 * freestanding, no imports (memset is memory.fill, -mbulk-memory).
 */
#include <stddef.h>
#include <stdint.h>
#include "opl3.h"

#define EXPORT(name) __attribute__((export_name(name)))

void *memset(void *d, int c, size_t n)
{
    __builtin_memset(d, c, n);
    return d;
}

static opl3_chip chip;
static int16_t samples[2 * 1024];       /* stereo */

/* A chip as just switched on, making samples at that rate. */
EXPORT("opl_reset") void opl_reset(uint32_t rate)
{
    OPL3_Reset(&chip, rate);
}

EXPORT("opl_write") void opl_write(uint32_t reg, uint32_t value)
{
    OPL3_WriteReg(&chip, (uint16_t)reg, (uint8_t)value);
}

/* n (at most opl_max_frames()) stereo pairs of int16 more, at opl_samples(). */
EXPORT("opl_generate") void opl_generate(uint32_t n)
{
    OPL3_GenerateStream(&chip, samples, n);
}

EXPORT("opl_samples") const int16_t *opl_samples(void)
{
    return samples;
}

EXPORT("opl_max_frames") uint32_t opl_max_frames(void)
{
    return sizeof samples / sizeof samples[0] / 2;
}
