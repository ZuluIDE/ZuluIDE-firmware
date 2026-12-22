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
#include "ZuluIDE_config.h"
#include <stddef.h>

#define ATAPI_AUDIO_CD_SECTOR_SIZE 2352

// Number of simultaneous transfer requests to pass to ide_phy.
#define ATAPI_TRANSFER_REQ_COUNT 2

// \todo - find a better way to link to the static backing data
extern IDEImageFile g_ide_imagefile;

// Generic ATAPI device implementation: encapsulated SCSI commands over ATA.
// Abstract class, use one of the subclasses (IDECDROMDevice)
class IDEATAPIDevice: public IDEDevice, public IDEImage::Callback
{
public:
    virtual void initialize(int devidx) override;
    virtual void print_device_config() override;
    virtual void reset() override;

    virtual void set_image(IDEImage *image);

    virtual bool handle_command(ide_registers_t *regs);

    virtual void handle_event(ide_event_t event);

    virtual bool is_packet_device() { return true; }

    virtual int get_udma_mode() override { return m_atapi_state.udma_mode; }

    virtual int get_mwdma_mode() override { return m_atapi_state.mwdma_mode; }

    virtual int get_swdma_mode() override { return m_atapi_state.swdma_mode; }

    virtual int get_pio_mode() override { return m_atapi_state.pio_mode; }

    virtual bool is_medium_present() override;

    virtual bool has_image() { return m_image != nullptr; }

    virtual uint64_t capacity() { return (m_image ? m_image->capacity() : 0); }

    virtual uint64_t capacity_lba() { return capacity() / m_devinfo.bytes_per_sector; }

    virtual void eject_button_poll(bool immediate);

    virtual void button_eject_media() override;

    virtual void eject_media() override;

    virtual void insert_media(IDEImage *image = nullptr) override;

    virtual bool insert_next_media(IDEImage *image = nullptr) override;

    virtual inline bool set_load_deferred(const char* image_name) override {return false;}
    virtual inline bool is_load_deferred() override {return false;}

    virtual void sd_card_inserted() override;

    virtual bool set_device_signature(ide_registers_t *regs, uint8_t error, bool was_reset) override;

    virtual void fill_device_signature(ide_registers_t *regs) override;

    virtual inline bool is_removable() override {return m_devinfo.removable;}

    virtual void loaded_new_media() override;

    virtual void eject_then_load_new_media() override;

    virtual inline bool is_loaded_without_media() override {return m_removable.loaded_without_media;}
    virtual void set_loaded_without_media(bool no_media) override;
    virtual inline void set_load_first_image_cb(void (*load_image_cb)()) override {m_removable.load_first_image_cb = load_image_cb;}

    // Not used currently
    virtual void poll() override {;};

    // Map from command index for command name for logging
    virtual const char *get_atapi_command_name(uint8_t cmd);

protected:
    // Records that a user requested an eject the host is currently preventing, and
    // reports it so the display and web interface can show the pending eject.
    // A deferred eject is a deferred load with no image name, see the deferred
    // handling in IDEZipDrive::atapi_start_stop_unit().
    void set_eject_deferred();

    // Clears a pending deferred eject once the media has actually been ejected.
    // Leaves a deferred load alone, that is completed by loading the image.
    void clear_eject_deferred();

    IDEImage *m_image;

    // Device type info is filled in by subclass
    struct {
        uint8_t devtype;
        bool removable;
        bool writable;
        uint32_t bytes_per_sector;
        uint8_t media_status_events;

        // Response to INQUIRY
        char atapi_vendor[8];
        char atapi_product[16];
        char atapi_version[4];

        // Profiles reported to GET CONFIGURATION
        uint16_t num_profiles;
        uint16_t profiles[8];
        uint16_t current_profile;

        // Medium type reported by MODE SENSE
        uint8_t medium_type;
    } m_devinfo;

    enum atapi_data_state_t {
        ATAPI_DATA_IDLE,
        ATAPI_DATA_WRITE,
        ATAPI_DATA_READ
    };

    // ATAPI command state
    struct {
        uint16_t bytes_req; // Host requested bytes per transfer
        uint8_t sense_key; // Latest error class
        uint16_t sense_asc; // Latest error details
        uint16_t unit_attention_sense_asc; // Keep unit attention asc separate, when not_ready is true, it would overwrite unit attention's asc
        uint16_t blocksize; // Block size for data transfers
        atapi_data_state_t data_state;
        int udma_mode;  // Negotiated udma mode, or negative if not enabled
        int mwdma_mode; // Multiword DMA mode, or negative if not enabled. Only one of the DMA modes is enabled.
        int swdma_mode; // Single word DMA mode, or negative if not enabled
        int pio_mode;   // PIO mode selected with SET FEATURES, 0 for the default mode
        bool dma_requested; // Host requests to use DMA transfer for current command
        bool unit_attention;
        bool unit_attention_reported; // Whether unit attention error has been reported to host for current media change
        bool not_ready;
        int crc_errors; // CRC errors in latest transfer
        // Write cache enabled: the last SD card write of a write command completes in the background.
        // Set from the write_cache setting, changed by the WCE bit of the caching mode page.
        bool write_cache_enabled;
        // The write command being handled allows its last SD card write to complete after the
        // command has completed (not FUA, not WRITE AND VERIFY)
        bool write_can_buffer;
        // The sense data is a deferred error (response code 71h) for the command at sense_info
        bool sense_deferred;
        uint32_t sense_info;
    } m_atapi_state;

    struct
    {
        bool loaded_without_media;
        void (*load_first_image_cb)();
        bool ejected;
        bool reinsert_media_on_inquiry;
        bool reinsert_media_after_eject;
        bool reinsert_media_after_sd_insert;
        bool prevent_removable;
        bool prevent_persistent;
        bool ignore_prevent_removal;
        bool receiving_event_status_notifications;
        uint32_t eject_time;
        bool is_load_deferred;
        char deferred_image_name[MAX_FILE_PATH+1];
    } m_removable;

    // Buffer used for responses, ide_phy code benefits from this being aligned to 32 bits
    // Enough for any inquiry/mode response and for up to one CD sector with Q subchannel
    union {
        uint32_t dword[592];
        uint16_t word[1184];
        uint8_t bytes[2368];
    } m_buffer;

    // IDE command handlers
    virtual bool cmd_nop(ide_registers_t *regs);
    virtual bool cmd_set_features(ide_registers_t *regs);
    virtual bool cmd_identify_packet_device(ide_registers_t *regs);
    virtual bool cmd_packet(ide_registers_t *regs);
    virtual bool cmd_device_reset(ide_registers_t *regs);
    virtual bool cmd_flush_cache(ide_registers_t *regs);
    virtual bool cmd_idle(ide_registers_t *regs);
    virtual bool cmd_check_power_mode(ide_registers_t *regs);
    // Hide unsupported commands from the normal log
    // Some BIOSes issue ATA command that ATAPI device don't support
    virtual bool cmd_unsupported(ide_registers_t *regs);
    // Send a standard command response without other actions
    virtual bool cmd_stubbed(ide_registers_t *regs);

    // Methods used by ATAPI command implementations

    // Send one or multiple data blocks synchronously and wait for transfer to finish
    bool atapi_send_data(const uint8_t *data, size_t blocksize, size_t num_blocks = 1);

    // Send one or multiple data block asynchronously.
    // Returns number of blocks written to buffer, or negative on error.
    ssize_t atapi_send_data_async(const uint8_t *data, size_t blocksize, size_t num_blocks = 1);

    // Query whether calling atapi_send_data_block() would proceed immediately.
    bool atapi_send_data_is_ready(size_t blocksize);

    // Send single data block. Waits for space in buffer, but doesn't wait for new transfer to finish.
    bool atapi_send_data_block(const uint8_t *data, uint16_t blocksize);

    // Wait for any previously started transfers to finish
    bool atapi_send_wait_finish();

    // Receive one or multiple data blocks synchronously
    bool atapi_recv_data(uint8_t *data, size_t blocksize, size_t num_blocks = 1);

    // Receive single data block
    bool atapi_recv_data_block(uint8_t *data, uint16_t blocksize);

    // Report error or successful completion of ATAPI command
    bool atapi_cmd_error(uint8_t sense_key, uint16_t sense_asc);
    virtual bool atapi_cmd_not_ready_error();
    bool atapi_cmd_ok();

    // Report a failed buffered write of an earlier command (m_write_buffer_error) as a deferred error
    bool atapi_deferred_error();

    // Byte 2 of the caching mode page for writable devices: the WCE bit for the given page control
    uint8_t caching_mode_page_flags(uint8_t page_ctrl);

    // ATAPI command handlers

    virtual bool handle_atapi_command_wrapper(const uint8_t *cmd);
    virtual bool handle_atapi_command(const uint8_t *cmd);
    virtual bool atapi_test_unit_ready(const uint8_t *cmd);
    virtual bool atapi_start_stop_unit(const uint8_t *cmd);
    virtual bool atapi_load_unload_medium(const uint8_t *cmd);
    virtual bool atapi_prevent_allow_removal(const uint8_t *cmd);
    virtual bool atapi_inquiry(const uint8_t *cmd);
    virtual bool atapi_mode_sense(const uint8_t *cmd);
    virtual bool atapi_mode_select(const uint8_t *cmd);
    virtual bool atapi_request_sense(const uint8_t *cmd);
    virtual bool atapi_get_configuration(const uint8_t *cmd);
    virtual bool atapi_get_event_status_notification(const uint8_t *cmd);
    virtual bool atapi_read_capacity(const uint8_t *cmd);
    virtual bool atapi_read(const uint8_t *cmd);
    virtual bool atapi_write(const uint8_t *cmd);
    virtual bool atapi_synchronize_cache(const uint8_t *cmd);

    // Fill in data fields of identify packet device response
    virtual void atapi_identify_packet_device_response(uint16_t *idf);

    // Read handlers
    virtual bool doRead(uint32_t lba, uint32_t transfer_len);
    virtual ssize_t read_callback(const uint8_t *data, size_t blocksize, size_t num_blocks);

    // Write handlers
    virtual bool doWrite(uint32_t lba, uint32_t transfer_len);
    virtual ssize_t write_callback(uint8_t *data, size_t blocksize, size_t num_blocks, bool first_xfer, bool last_xfer);

    // ATAPI mode pages
    virtual size_t atapi_get_mode_page(uint8_t page_ctrl, uint8_t page_idx, uint8_t *buffer, size_t max_bytes);
    virtual void atapi_set_mode_page(uint8_t page_ctrl, uint8_t page_idx, const uint8_t *buffer, size_t length);

    // ATAPI get_configuration responses
    virtual size_t atapi_get_configuration(uint8_t return_type, uint16_t feature, uint8_t *buffer, size_t max_bytes);

    // ATAPI standard inquiry string settings
    void set_inquiry_strings(const char* default_vendor, const char* default_product, const char* default_version);

    // Set not ready if enabled via config ini
    virtual void set_not_ready(bool not_ready);

    // shared memory for when a temporary filename is need
    char m_filename[MAX_FILE_PATH + 1];

};
