#pragma once
/* The two audio cores contend for cached flash instructions. The selected
 * render kernels fit in the existing executable SRAM copied at startup. */
#if defined(CF_UNIT) && !defined(__APPLE__) && !defined(__linux__) && !defined(_WIN32)
#define CF_DSP_RAM 1                              /* (the unit: RAM code and RAM tables, usb_audio_stream.c too) */
#define CF_DSP_HOT __attribute__((section(".ram_text"), noinline))
#define CF_DSP_CALL(fn) ((__typeof__(&fn))cf_dsp_fn_address((void *)&fn))
static inline __attribute__((always_inline)) void *cf_dsp_fn_address(void *fn) { void *volatile address = fn; return address; }
#else
#define CF_DSP_HOT __attribute__((noinline))
#define CF_DSP_CALL(fn) fn
#endif
