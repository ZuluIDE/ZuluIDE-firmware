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

// High-level implementation of IDE command handling
// Refer to https://pdos.csail.mit.edu/6.828/2005/readings/hardware/ATA-d1410r3a.pdf

#pragma once

#include "ide_constants.h"
#include "ide_phy.h"
#include "ide_imagefile.h"

// This interface is used for implementing emulated IDE devices
class IDEDevice
{
public:
    // Loads configuration
    virtual void initialize(int devidx);

    // Finishes initialization after the first image has been loaded
    virtual void post_image_setup();

    // Human-readable device type name for log messages
    virtual const char* get_type_name() const { return "Device"; }

    // Print device configuration to log
    virtual void print_device_config();

    // Resets member variables after IDE/ATA reset
    virtual void reset() = 0;

    // Set image backing file to access
    virtual void set_image(IDEImage *image) = 0;

    // polls eject buttons status
    virtual void eject_button_poll(bool immediate) = 0;

    virtual void button_eject_media() {;}

    virtual void eject_media() {;}

    // device medium is present
    virtual bool is_medium_present() = 0;

    // tests if an image is open
    virtual bool has_image() = 0;

    // Called whenever new command is received from host.
    // The handler should use ide_phy_send_msg() to send response.
    // Returning false results in IDE_ERROR_ABORT response.
    virtual bool handle_command(ide_registers_t *regs) = 0;

    // Called for other PHY events than new commands
    // Implementation can be empty.
    virtual void handle_event(ide_event_t event) = 0;

    // Returns true if this device implements the ATAPI packet command set
    virtual bool is_packet_device() { return false; }

    // Negotiated DMA modes, negative if not enabled. Only one of them is enabled at a time.
    virtual int get_udma_mode() = 0;
    virtual int get_mwdma_mode() = 0;
    virtual int get_swdma_mode() = 0;

    // PIO mode selected with SET FEATURES, 0 for the default mode
    virtual int get_pio_mode() = 0;

    // Returns true if this device does not use the IORdy signal
    virtual bool disables_iordy() { return false; }

    // Sets the device signature, can be used as a ata command and passed regs
    // or used standalone when regs == nullptr
    virtual bool set_device_signature(ide_registers_t *regs, uint8_t error, bool was_reset) = 0;

    // Set signature values for ide register
    virtual void fill_device_signature(ide_registers_t *regs) = 0;

    // Called when an SD card is reinserted
    virtual void sd_card_inserted() = 0;

    // For removable media devices - insert current
    virtual void insert_media(IDEImage *image = nullptr) = 0;

    // For removable media devices - insert next. Return true if media was loaded
    virtual bool insert_next_media(IDEImage *image = nullptr) = 0;

    // Deferred loading status
    virtual bool set_load_deferred(const char* image_name) = 0;
    virtual bool is_load_deferred() = 0;

    // The default value of the zuluide.ini setting atapi_intrq
    virtual bool atapi_intrq_default_on() {return false;}

    // Is device removable
    virtual bool is_removable() = 0;

    // Run when new media is loaded
    virtual void loaded_new_media() = 0;

    // Run when media first needs to be ejected and then loaded
    // Does not require loaded_new_media()
    virtual void eject_then_load_new_media() = 0;

    // This is the state of media for the device at init or SD insertion
    virtual bool is_loaded_without_media() = 0;
    virtual void set_loaded_without_media(bool no_media) = 0;
    virtual void set_load_first_image_cb(void (*load_image_cb)()) = 0;

    // A general polling function for changes in state that need to be handled outside of command handling
    virtual void poll() = 0;

protected:
    struct {
        int dev_index;
        int max_udma_mode;
        int max_mwdma_mode;
        int max_swdma_mode;
        // DMA mode from the force_dma_mode setting, active at power on and after hardware reset
        // until SET FEATURES changes it. Only one of these is 0 or larger, all are -1 when not set.
        int forced_udma_mode;
        int forced_mwdma_mode;
        int forced_swdma_mode;
        // force_dma_mode = none: no DMA mode at power on, including the ATAPI UDMA0 fallback,
        // until SET FEATURES selects one
        bool force_dma_none;
        int max_pio_mode;
        int max_blocksize;
        uint8_t max_set_multiple;
        // Response to IDENTIFY PACKET DEVICE/IDENTIFY DEVICE
        char ata_model[40];
        char ata_revision[8];
        char ata_serial[20];
        int ide_cylinders;
        int ide_heads;
        int ide_sectors;
        int access_delay;
        int ide_identify_gencfg;
        int block_read_delay_us;
        int block_write_delay_us;
        bool supports_iordy;
        // write_cache setting: write cache state at power on and after reset,
        // for devices that can complete writes after the SD card write has started
        bool write_cache;
    } m_devconfig;

    ide_phy_capabilities_t  m_phy_caps;

    // A write cache can be enabled only when SD card writes can complete in the background
    static bool write_cache_supported();

    // A buffered SD card write of this device failed after its write command had completed.
    // ATA devices report it with the next FLUSH CACHE, ATAPI devices as a deferred error.
    struct {
        bool pending;
        uint32_t lba; // Start LBA of the write command
    } m_write_buffer_error;

    // Record this device as the issuer of the SD card write that was just buffered.
    // Call after the write command's data has been passed to the SD card.
    void set_write_buffer_owner(uint32_t lba);

    // Turn any new buffered SD card write failure into a pending error of the device that issued the write
    static void check_write_buffer_failures();

    // Complete a buffered SD card write that is still in progress, then check for failures.
    // Returns false and logs if the SD card could not complete it.
    bool sync_write_buffer(const char *context);

    // Fill IDENTIFY (PACKET) DEVICE word 63 with the Multiword DMA modes supported up to max_mode
    // and the active mode, and words 65..66 with the Multiword DMA cycle times.
    // Nothing is filled if max_mode is negative.
    void identify_mwdma_modes(uint16_t *idf, int max_mode, int active_mode);

    // Fill IDENTIFY (PACKET) DEVICE word 62 with the Single word DMA modes supported up to max_mode
    // and the active mode, and word 52 with the DMA timing mode of ATA-1.
    // Nothing is filled if max_mode is negative.
    void identify_swdma_modes(uint16_t *idf, int max_mode, int active_mode);

    // Parse the force_dma_mode setting ("none", "udmaX", "mwdmaX" or "swdmaX") into m_devconfig.
    // Must be called after the max DMA modes have been limited to the PHY capabilities.
    void parse_force_dma_mode();

    // If force_dma_mode is set, enable that DMA mode in the given device DMA mode state,
    // disabling the other DMA modes, or disable all DMA modes for "none", and return true.
    // Otherwise leave the state unchanged and return false.
    bool apply_force_dma_mode(int &udma_mode, int &mwdma_mode, int &swdma_mode);

    void formatDriveInfoField(char *field, int fieldsize, bool align_right);
    void set_ident_strings(const char* default_model, const char* default_serial, const char* default_revision);
};

// Initialize the protocol layer with devices
void ide_protocol_init(IDEDevice *primary, IDEDevice *secondary);

// Get phy config as information to device implementations
const ide_phy_config_t *ide_protocol_get_config();

// Call this periodically to process events
void ide_protocol_poll();

// Return the minumum cycle time for a give pio mode and if iordy is enabled
uint16_t ide_min_pio_cycle_time(uint8_t pio_mode, bool iordy_enabled);

