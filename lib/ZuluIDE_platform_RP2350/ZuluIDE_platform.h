/**
 * ZuluIDE™ - Copyright (c) 2023 Rabbit Hole Computing™
 *
 * ZuluIDE™ firmware is licensed under the GPL version 3 or any later version. 
 *
 * https://www.gnu.org/licenses/gpl-3.0.html
 * ----
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version. 
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details. 
 *
 * Under Section 7 of GPL version 3, you are granted additional
 * permissions described in the ZuluIDE Hardware Support Library Exception
 * (GPL-3.0_HSL_Exception.md), as published by Rabbit Hole Computing™.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

// Platform-specific definitions for ZuluSCSI RP2040 hardware.

#pragma once

#include <stdint.h>
#include <Arduino.h>
#include "ZuluIDE_platform_gpio.h"
#include <Wire.h>
#include <zuluide/observable.h>
#include <zuluide/observable_safe.h>
#include <zuluide/observer_transfer.h>
#include <zuluide/control/input_interface.h>
#include <zuluide/control/display_state.h>
#include <zuluide/status/system_status.h>
#include <zuluide/status/device_control_safe.h>
#include <zuluide/pipe/image_response_pipe.h>
#include <zuluide/control/select_controller_src_type.h>

#include <pico/util/queue.h>

/* These are used in debug output and default SCSI strings */
extern const char *g_platform_name;
#define PLATFORM_NAME "ZuluIDE V2"
#define PLATFORM_REVISION "2.0"
#define SD_USE_SDIO 1

#ifndef PLATFORM_VDD_WARNING_LIMIT_mV
// TODO: Fix for RP2350
#define PLATFORM_VDD_WARNING_LIMIT_mV 0
//#define PLATFORM_VDD_WARNING_LIMIT_mV 3000
#endif

// Debug logging function, can be used to print to e.g. serial port.
// May get called from interrupt handlers.
void platform_log(const char *s);
void platform_emergency_log_save();

// Timing and delay functions.
// Arduino platform already provides these
// unsigned long millis(void);
// void delay(unsigned long ms);
// void delayMicroseconds(unsigned long us);

// Initialize SD card and GPIO configuration
void platform_init();

// Just enough for the bootloader
void platform_minimal_init();

// Initialization for main application, not used for bootloader
void platform_late_init();

// Initialize the SD card and mount its file system, returns the result of SD.begin()
bool platform_sd_card_init();

// Determine if DASP has been asserted on boot
bool platform_is_dasp_on_boot();
void platform_set_dasp_on_boot(bool value);

// Write the status LED through the mux
void platform_write_led(bool state);
#define LED_ON()  platform_write_led(true)
#define LED_OFF() platform_write_led(false)
void platform_set_blink_status(bool status);
void platform_write_led_override(bool state);
#define LED_ON_OVERRIDE()  platform_write_led_override(true)
#define LED_OFF_OVERRIDE()  platform_write_led_override(false)

// Disable the status LED
void platform_disable_led(void);
void platform_enable_led(void);
bool platform_is_led_enabled(void);

void platform_init_eject_button(uint8_t eject_button);

// Returns the state of any platform-specific buttons.
// The returned value should be a mask for buttons 1-8 in bits 0-7 respectively,
// where '1' is a button pressed and '0' is a button released.
// Debouncing logic is left up to the specific implementation.
// This function should return without significantly delay.
uint8_t platform_get_buttons();

// Query IDE device id 0/1 requested on hardware DIP switches.
// If platform has no DIP switches, returns 0.
int platform_get_device_id(void);

// Setup soft watchdog if supported
void platform_reset_watchdog();

// Reset MCU into UF2 bootloader mode.
// Not defined in ZuluIDE_reboot_platform.cpp, because it is RP2350 specific
void platform_reset_mcu_uf2();

#ifdef PLATFORM_MASS_STORAGE
// Returns true while the USB SD card reader loop is running.
bool platform_in_msc_mode();
// Signal the running MSC loop to exit on its next iteration.
void platform_request_msc_exit();
#endif

// Poll function that is called every few milliseconds.
// The SD card is free to access during this time, and pauses up to
// few milliseconds shouldn't disturb SCSI communication.
void platform_poll(bool only_from_main = false);

// Output log of USB serial console
void usb_log_poll();

// Set callback that will be called during data transfer to/from SD card.
// This can be used to implement simultaneous transfer to SCSI bus.
typedef void (*sd_callback_t)(uint32_t bytes_complete);
void platform_set_sd_callback(sd_callback_t func, const uint8_t *buffer);

// While enabled, SD card writes can return as soon as the data has been copied to the
// SDIO driver's write buffer, and the write completes in the background.
// Any later SD card access waits for it to complete, and retries it after a CRC error.
#define PLATFORM_HAS_SD_WRITE_BUFFERING 1
void platform_set_sd_write_buffering(bool enable);

// Number of buffered SD card writes since startup that failed even after retry
uint32_t platform_get_sd_write_buffer_failures();

/**
   This mutex is used to prevent saving the log file to the SD card while reading the file system.
   A more robust file access method is needed, but this is fixing the problem for now, even though
   it is rather ham-handed.
 */
mutex_t* platform_get_log_mutex();

/**
   Used to poll the input hardware.
 */
void platform_poll_input();


/* serial ready for writing */
bool platform_serial_ready();

/* write directly to the serial port*/
size_t platform_serial_write(uint8_t *buf, size_t len);

/* true when all log data has been sent over USB serial */
bool platform_usb_log_is_flushed();

// Reprogram firmware in main program area.
// The flash is divided to three sections in rp2350.ld:
// 1. 128 kB encrypted HSL
// 2. 128 kB SD card bootloader
// 3. 768 kB main firmware
//
// We want to upgrade 1. and 3., but not 2.
// This sets PLATFORM_BOOTLOADER_SIZE to 0 so that ZuluIDE_bootloader.cpp
// gives us the full firmware.
//
// The section 2 programming commands are ignored in platform_rewrite_flash_page()
// to avoid overwriting the bootloader itself.
#define PLATFORM_FLASH_TOTAL_SIZE (1020 * 1024)
#define PLATFORM_FLASH_PAGE_SIZE 4096
#ifndef RP2040_DISABLE_BOOTLOADER
#define PLATFORM_BOOTLOADER_SIZE 0
bool platform_rewrite_flash_page(uint32_t offset, uint8_t buffer[PLATFORM_FLASH_PAGE_SIZE]);
void platform_boot_to_main_firmware();
#endif


// SD card driver for SdFat
class SdioConfig;
extern SdioConfig g_sd_sdio_config;
#define SD_CONFIG g_sd_sdio_config
#define SD_CONFIG_CRASH g_sd_sdio_config


// Logic sniffer for IDE bus communication
#define PLATFORM_HAS_SNIFFER 1
bool platform_enable_sniffer(const char *filename, bool passive);

// This should only be called when SDIO card is not being accessed by other code.
void platform_sniffer_poll();
