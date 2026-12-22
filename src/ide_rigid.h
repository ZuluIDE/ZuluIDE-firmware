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

// Implements IDE command handlers for generic ATAPI device.

#pragma once

#include "ide_protocol.h"
#include "ide_imagefile.h"
#include <stddef.h>

// Number of simultaneous transfer requests to pass to ide_phy.
#define ATAPI_TRANSFER_REQ_COUNT 2

// Generic PATA rigid device implementation:)
class IDERigidDevice: public IDEDevice, public IDEImage::Callback
{
public:
    virtual void initialize(int devidx) override;

    virtual const char* get_type_name() const override { return "Hard Drive"; }

    virtual void print_device_config() override;

    virtual void post_image_setup() override;

    virtual void reset() override;

    virtual void set_image(IDEImage *image);

    virtual bool handle_command(ide_registers_t *regs);

    virtual void handle_event(ide_event_t event);

    virtual bool disables_iordy() override { return true; }

    virtual bool is_packet_device() { return false; }

    virtual int get_udma_mode() override { return m_ata_state.udma_mode; }

    virtual int get_mwdma_mode() override { return m_ata_state.mwdma_mode; }

    virtual int get_swdma_mode() override { return m_ata_state.swdma_mode; }

    virtual int get_pio_mode() override { return m_ata_state.pio_mode; }

    virtual bool is_medium_present() {return has_image();}

    virtual bool has_image() { return m_image != nullptr; }

    virtual uint64_t capacity() { return (m_image ? m_image->capacity() : 0); }

    virtual uint64_t capacity_lba() { return capacity() / m_devinfo.bytes_per_sector; }

    virtual bool set_device_signature(ide_registers_t *regs, uint8_t error, bool was_reset) override;

    virtual void fill_device_signature(ide_registers_t *regs) override;

    virtual inline void eject_button_poll(bool immediate) override {;}

    virtual inline void sd_card_inserted() override {;}

    virtual void insert_media(IDEImage *image = nullptr) override;

    virtual inline bool insert_next_media(IDEImage *image = nullptr) override {return false;}

    virtual inline bool set_load_deferred(const char* image_name) override {return false;}
    virtual inline bool is_load_deferred() override {return false;}

    virtual inline bool is_removable() override {return false;}
    virtual inline bool is_loaded_without_media() override {return false;}
    virtual inline void set_loaded_without_media(bool no_media) override{;}

    virtual inline void loaded_new_media() override {;}
    virtual inline void eject_then_load_new_media() override {;}

    virtual inline void set_load_first_image_cb(void (*load_image_cb)()) override {;}

    virtual void poll() override;

protected:
    IDEImage *m_image;

    // Device type info is filled in by subclass
    struct {
        uint8_t devtype;
        bool removable;
        bool writable;
        uint32_t bytes_per_sector;
        // uint8_t media_status_events;
        uint8_t sectors_per_track;
        uint8_t heads;
        uint16_t cylinders;
        uint8_t current_sectors;
        uint8_t current_heads;
        uint16_t current_cylinders;
        uint32_t seek_delay_ms;
        uint32_t seek_start_time_ms;
        bool seek_executed;
    } m_devinfo;

    enum ata_data_state_t {
        ATA_DATA_IDLE,
        ATA_DATA_WRITE,
        ATA_DATA_READ
    };

    // ATA command state
    struct {
        uint16_t blocksize; // Block size for data transfers
        ata_data_state_t data_state;
        int udma_mode;  // Negotiated udma mode, or negative if not enabled
        int mwdma_mode; // Multiword DMA mode, or negative if not enabled. Only one of the DMA modes is enabled.
        int swdma_mode; // Single word DMA mode, or negative if not enabled
        int pio_mode;   // PIO mode selected with SET FEATURES, 0 for the default mode
        bool dma_requested; // Host requests to use DMA transfer for current command
        int crc_errors; // CRC errors in latest transfer
        uint8_t multiple_mode_sectors;  // Number of sectors configured, or 0 for disabled
        uint32_t datain_track_sectors;  // Sectors for PHY to track in next PIO data in transfer, 0 for disabled
        // Write cache enabled: the last SD card write of a write command completes in the background.
        // Set from the write_cache setting, changed by SET FEATURES 02h/82h.
        bool write_cache_enabled;
        // SET FEATURES CCh: software reset reverts features to their power-on defaults.
        // Off at power on (66h), so that a software reset keeps them, like the DMA mode.
        bool revert_to_poweron;
    } m_ata_state;

    struct
    {
        bool ejected;
        bool reinsert_media_on_inquiry;
        bool reinsert_media_after_eject;
    } m_removable;

    // Track current read LBA for debugging
    uint32_t m_current_read_lba = 0xFFFFFFFF;

    // Buffer used for responses, ide_phy code benefits from this being aligned to 32 bits
    // Enough for any inquiry/mode response and for up to one CD sector.
    union {
        uint32_t dword[588];
        uint16_t word[1176];
        uint8_t bytes[2352];
    } m_buffer;

    // IDE command handlers
    virtual bool cmd_nop(ide_registers_t *regs);
    virtual bool cmd_packet_abort(ide_registers_t *regs);
    virtual bool cmd_set_features(ide_registers_t *regs);
    virtual bool cmd_seek(ide_registers_t *regs);
    virtual bool cmd_read(ide_registers_t *regs, bool dma_transfer, bool verify_only, bool is_multiple);
    virtual bool cmd_write(ide_registers_t *regs, bool dma_transfer, bool is_multiple);
    virtual bool cmd_flush_cache(ide_registers_t *regs);
    virtual bool cmd_read_buffer(ide_registers_t *regs);
    virtual bool cmd_write_buffer(ide_registers_t *regs);
    virtual bool cmd_init_dev_params(ide_registers_t *regs);
    virtual bool cmd_identify_device(ide_registers_t *regs);
    virtual bool cmd_set_multiple_mode(ide_registers_t *regs);
    virtual bool cmd_recalibrate(ide_registers_t *regs);
    virtual bool cmd_standby(ide_registers_t *regs);
    virtual bool cmd_idle(ide_registers_t *regs);
    virtual bool cmd_check_power_mode(ide_registers_t *regs);
    virtual bool cmd_get_media_status(ide_registers_t *regs);
    virtual bool cmd_stubbed(ide_registers_t *regs);

    // Helper methods
    // convert lba to cylinder, head, sector values
    void lba2chs(const uint32_t lba, uint16_t &cylinder, uint8_t &head, uint8_t &sector);
    // Methods used by ATA command implementations
    // send data
    ssize_t ata_send_data(const uint8_t *data, size_t blocksize, size_t num_blocks);
    // Send single data block. Waits for space in buffer, but doesn't wait for new transfer to finish.
    bool ata_send_data_block(const uint8_t *data, uint16_t blocksize);
    // Wait for any previously started transfers to finish
    bool ata_send_wait_finish();
    // Receive one or multiple data blocks synchronously
    bool ata_recv_data(uint8_t *data, size_t blocksize, size_t num_blocks = 1, bool first_xfer = true, bool last_xfer = true);
    // Receive single data block
    bool ata_recv_data_block(uint8_t *data, uint16_t blocksize);

    // Methods used by ATAPI command implementations

    // Send one or multiple data blocks synchronously and wait for transfer to finish
    bool ata_send_chunked_data(const uint8_t *data, size_t blocksize, size_t num_blocks = 1);

    // Report error or successful completion of ATAPI command
    bool atapi_cmd_error(uint8_t sense_key, uint16_t sense_asc);
    bool atapi_cmd_ok();

    // ATAPI command handlers

    // Read handlers
    virtual ssize_t read_callback(const uint8_t *data, size_t blocksize, size_t num_blocks);

    // Write handlers
    virtual ssize_t write_callback(uint8_t *data, size_t blocksize, size_t num_blocks, bool first_xfer, bool last_xfer);
};


