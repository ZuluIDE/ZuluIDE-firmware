/* Configuration for RP2350_SDIO library */

#pragma once

#include "ZuluIDE_platform_gpio.h"
#include "ZuluIDE_platform.h"
#include <ZuluIDE_log.h>

// #define SDIO_BREAKPOINT_ON_ERROR
// #define ZULUIDE_DEBUG_SDIO

// SDIO error messages are logged only to debug log, because normally
// the problem can be reported through SCSI status.
#ifdef SDIO_BREAKPOINT_ON_ERROR
#define SDIO_ERRMSG(txt, arg1, arg2) do{dbgmsg(txt, " ", (uint32_t)(arg1), " ", (uint32_t)(arg2)); asm("bkpt");} while(0)
#else
#define SDIO_ERRMSG(txt, arg1, arg2) dbgmsg(txt, " ", (uint32_t)(arg1), " ", (uint32_t)(arg2))
#endif

// SDIO debug messages are normally disabled because they are very verbose
#ifdef ZULUIDE_DEBUG_SDIO
#define SDIO_DBGMSG(txt, arg1, arg2) dbgmsg(txt, " ", (uint32_t)(arg1), " ", (uint32_t)(arg2))
#endif

// Critical messages are logged always
#define SDIO_CRITMSG(txt, arg1, arg2) logmsg(txt, " ", (uint32_t)(arg1), " ", (uint32_t)(arg2))

// PIO block to use
#define SDIO_PIO pio1
#define SDIO_SM  0

// GPIO configuration
#define SDIO_GPIO_FUNC GPIO_FUNC_PIO1
#define SDIO_GPIO_SLEW GPIO_SLEW_RATE_FAST
#define SDIO_GPIO_DRIVE GPIO_DRIVE_STRENGTH_8MA

// DMA channels to use
#define SDIO_DMACH_A 0
#define SDIO_DMACH_B 1
#define SDIO_DMAIRQ_IDX 1
#define SDIO_DMAIRQ DMA_IRQ_1

#define SDIO_DEFAULT_SPEED SDIO_HIGHSPEED_OVERCLOCK
#define SDIO_MAX_CLOCK_RATE_EXCEED_PERCENT 15

#define SDIO_SDFAT_PREFETCH_BUFFER 8192

// Write buffer for the last SD card write of an ATA write command, see IDEImageFile::write().
// If the last write is larger, only its final 8 kB complete in the background.
// The memory is shared with the prefetch buffer.
#define SDIO_SDFAT_WRITE_BUFFER 8192

// GPIO pins come from platform header
// #define SDIO_CLK 34
// #define SDIO_CMD 35
// #define SDIO_D0  36
// #define SDIO_D1  37
// #define SDIO_D2  38
// #define SDIO_D3  39
// #define SDIO_PIO_IOBASE 16
