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

#include "ide_atapi.h"
#include "ide_utils.h"
#include "atapi_constants.h"
#include "ZuluIDE.h"
#include "ZuluIDE_config.h"
#include <minIni.h>
#include <zuluide/images/image_iterator.h>
#include <status/status_controller.h>
#include "ide_activity.h"

extern zuluide::status::StatusController g_StatusController;
extern zuluide::status::SystemStatus g_previous_controller_status;

// Map from command index for command name for logging
const char *IDEATAPIDevice::get_atapi_command_name(uint8_t cmd)
{
    switch (cmd)
    {
#define CMD_NAME_TO_STR(name, code) case code: return #name;
    ATAPI_COMMAND_LIST(CMD_NAME_TO_STR)
#undef CMD_NAME_TO_STR
        default: return "UNKNOWN_CMD";
    }
}

void IDEATAPIDevice::initialize(int devidx)
{
    memset(&m_devinfo, 0, sizeof(m_devinfo));
    memset(&m_removable, 0, sizeof(m_removable));
    m_removable.reinsert_media_after_eject = ini_getbool("IDE", "reinsert_media_after_eject", true, CONFIGFILE);
    m_removable.reinsert_media_on_inquiry = ini_getbool("IDE", "reinsert_media_on_inquiry", true, CONFIGFILE);
    m_removable.reinsert_media_after_sd_insert = ini_getbool("IDE", "reinsert_media_on_sd_insert", true, CONFIGFILE);
    m_removable.ignore_prevent_removal = ini_getbool("IDE", "ignore_prevent_removal", false, CONFIGFILE);
    m_removable.ejected = false;
    if (m_devinfo.removable && !m_removable.ignore_prevent_removal)
        logmsg("Respecting host preventing removal of media");
    memset(&m_atapi_state, 0, sizeof(m_atapi_state));
    // No DMA mode at power on, as after hardware reset, until the host selects one with SET FEATURES
    // or the force_dma_mode setting enables one. See the UDMA0 fallback in cmd_packet()
    m_atapi_state.udma_mode = -1;
    m_atapi_state.mwdma_mode = -1;
    m_atapi_state.swdma_mode = -1;
    IDEDevice::initialize(devidx);
    apply_force_dma_mode(m_atapi_state.udma_mode, m_atapi_state.mwdma_mode, m_atapi_state.swdma_mode);
    m_atapi_state.write_cache_enabled = write_cache_supported() && m_devconfig.write_cache;
}

void IDEATAPIDevice::print_device_config()
{
    char imgfile[MAX_FILE_PATH + 1];
    if (!m_image || !m_image->get_image_name(imgfile, sizeof(imgfile))) strcpy(imgfile, "not loaded");
    logmsg("-- Generic ATAPI device, image ", imgfile);
    IDEDevice::print_device_config();
}

void IDEATAPIDevice::reset()
{
    m_removable.prevent_persistent = false;
    m_removable.prevent_removable = false;
}

void IDEATAPIDevice::set_image(IDEImage *image)
{
    m_image = image;
    // \todo disabling for now, may add back as zuluide.ini settings
    // m_atapi_state.unit_attention = true;
    // m_atapi_state.sense_asc = ATAPI_ASC_MEDIUM_CHANGE;
}

bool IDEATAPIDevice::handle_command(ide_registers_t *regs)
{
    delay(m_devconfig.access_delay);

    switch (regs->command)
    {
        // Commands superseded by the ATAPI packet interface
        case IDE_CMD_IDENTIFY_DEVICE:   [[fallthrough]];
        case IDE_CMD_READ_SECTORS:      [[fallthrough]];
        case IDE_CMD_READ_SECTORS_EXT:
            return set_device_signature(regs, IDE_ERROR_ABORT, false);
        case IDE_CMD_EXECUTE_DEVICE_DIAGNOSTIC:
            return set_device_signature(regs, IDE_ERROR_EXEC_DEV_DIAG_DEV0_PASS, false);
        // Supported IDE commands
        case IDE_CMD_NOP: return cmd_nop(regs);
        case IDE_CMD_SET_FEATURES: return cmd_set_features(regs);
        case IDE_CMD_IDENTIFY_PACKET_DEVICE: return cmd_identify_packet_device(regs);
        case IDE_CMD_PACKET: return cmd_packet(regs);
        case IDE_CMD_DEVICE_RESET: return cmd_device_reset(regs);
        case IDE_CMD_FLUSH_CACHE: return cmd_flush_cache(regs);
        case IDE_CMD_IDLE_IMMEDIATE_95H:    [[fallthrough]];
        case IDE_CMD_IDLE_IMMEDIATE_E1H:    [[fallthrough]];
        case IDE_CMD_IDLE_97H:              [[fallthrough]];
        case IDE_CMD_IDLE_E3H:              return cmd_idle(regs);
        case IDE_CMD_CHECK_POWER_MODE: return cmd_check_power_mode(regs);
        case IDE_CMD_SET_MULTIPLE_MODE:         [[fallthrough]];
        case IDE_CMD_INIT_DEV_PARAMS: return    cmd_unsupported(regs);
        case IDE_CMD_SLEEP_99H: [[fallthrough]];
        case IDE_CMD_SLEEP_E6H: return cmd_stubbed(regs);
        default: return false;
    }
}

void IDEATAPIDevice::handle_event(ide_event_t evt)
{
    if (evt == IDE_EVENT_HWRST || evt == IDE_EVENT_SWRST)
    {
        if (evt == IDE_EVENT_HWRST)
        {
            // No DMA mode until host selects one, see the UDMA0 fallback in cmd_packet(),
            // unless the force_dma_mode setting enables one
            m_atapi_state.udma_mode = -1;
            m_atapi_state.mwdma_mode = -1;
            m_atapi_state.swdma_mode = -1;
            apply_force_dma_mode(m_atapi_state.udma_mode, m_atapi_state.mwdma_mode, m_atapi_state.swdma_mode);

            m_atapi_state.unit_attention = true;
            m_atapi_state.unit_attention_sense_asc = ATAPI_ASC_RESET_OCCURRED;

            // Mode parameters revert to their defaults. A write still in progress
            // completes before the next SD card access either way.
            m_atapi_state.write_cache_enabled = write_cache_supported() && m_devconfig.write_cache;
        }

        set_device_signature(nullptr, 0, true);
    }
}

bool IDEATAPIDevice::cmd_nop(ide_registers_t *regs)
{
    // CMD_NOP always fails with CMD_ABORTED
    regs->error = IDE_ERROR_ABORT;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_ERR);
    return true;
}

// Set configuration based on register contents
bool IDEATAPIDevice::cmd_set_features(ide_registers_t *regs)
{
    uint8_t feature = regs->feature;

    regs->error = 0;
    if (feature == IDE_SET_FEATURE_TRANSFER_MODE)
    {
        uint8_t mode = regs->sector_count;
        uint8_t mode_major = mode >> 3;
        uint8_t mode_minor = mode & 7;

        if (mode_major == 0)
        {
            logmsg("-- DEV", m_devconfig.dev_index, ": Set PIO default transfer mode");
            m_atapi_state.pio_mode = 0;
            ide_phy_set_pio_mode(0);
        }
        else if (mode_major == 1 && mode_minor <= m_devconfig.max_pio_mode)
        {
            logmsg("-- DEV", m_devconfig.dev_index, ": Set PIO transfer mode ", (int)mode_minor);
            m_atapi_state.pio_mode = mode_minor;
            ide_phy_set_pio_mode(mode_minor);
        }
        else if (mode_major == 2 && mode_minor <= m_devconfig.max_swdma_mode)
        {
            // Only one DMA mode is enabled at a time
            m_atapi_state.swdma_mode = mode_minor;
            m_atapi_state.mwdma_mode = -1;
            m_atapi_state.udma_mode = -1;
            logmsg("-- DEV", m_devconfig.dev_index, ": Set Single word DMA transfer mode ", (int)mode_minor);
        }
        else if (mode_major == 4 && mode_minor <= m_devconfig.max_mwdma_mode)
        {
            m_atapi_state.mwdma_mode = mode_minor;
            m_atapi_state.swdma_mode = -1;
            m_atapi_state.udma_mode = -1;
            logmsg("-- DEV", m_devconfig.dev_index, ": Set Multiword DMA transfer mode ", (int)mode_minor);
        }
        else if (mode_major == 8 && mode_minor <= m_devconfig.max_udma_mode)
        {
            m_atapi_state.udma_mode = mode_minor;
            m_atapi_state.mwdma_mode = -1;
            m_atapi_state.swdma_mode = -1;
            logmsg("-- DEV", m_devconfig.dev_index, ": Set UDMA transfer mode ", (int)mode_minor);
        }
        else
        {
            logmsg("-- DEV", m_devconfig.dev_index, ": Unsupported mode ", mode, " (major ", (int)mode_major, " minor ", (int)mode_minor, ")");
            regs->error = IDE_ERROR_ABORT;
        }
    }
    else if (feature == IDE_SET_FEATURE_DISABLE_REVERT_TO_POWERON)
    {
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Disable revert to power-on defaults");
    }
    else if (feature == IDE_SET_FEATURE_ENABLE_REVERT_TO_POWERON)
    {
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Enable revert to power-on defaults");
    }
    else
    {
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Unknown SET_FEATURE: ", feature);
        regs->error = IDE_ERROR_ABORT;
    }

    ide_phy_set_regs(regs);
    if (regs->error == 0)
    {
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    }
    else
    {
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC| IDE_STATUS_ERR);
    }

    return true;
}

// "ATAPI devices shall swap bytes for ASCII fields to maintain compatibility with ATA."
static void copy_id_string(uint16_t *dst, size_t maxwords, const char *src)
{
    for (size_t i = 0; i < maxwords; i++)
    {
        uint8_t b0 = (*src != 0) ? (*src++) : ' ';
        uint8_t b1 = (*src != 0) ? (*src++) : ' ';

        dst[i] = ((uint16_t)b0 << 8) | b1;
    }
}

void IDEATAPIDevice::atapi_identify_packet_device_response(uint16_t *idf)
{
    copy_id_string(&idf[IDE_IDENTIFY_OFFSET_SERIAL_NUMBER], 10, m_devconfig.ata_serial);
    copy_id_string(&idf[IDE_IDENTIFY_OFFSET_FIRMWARE_REV], 4, m_devconfig.ata_revision);
    copy_id_string(&idf[IDE_IDENTIFY_OFFSET_MODEL_NUMBER], 20, m_devconfig.ata_model);

    idf[IDE_IDENTIFY_OFFSET_GENERAL_CONFIGURATION] = 0x8000 | (m_devinfo.devtype << 8) | (m_devinfo.removable ? 0x80 : 0); // Device type

    const ide_phy_config_t *phycfg = ide_protocol_get_config();
    if (phycfg->enable_packet_intrq)
    {
        // Setting IRQ when device is ready to receive ATAPI packet is defined
        // in the ATAPI standard but seems to be rarely used and poorly supported
        // in the real world. Use it only if specifically requested in the ini file.
        idf[IDE_IDENTIFY_OFFSET_GENERAL_CONFIGURATION] |= (1 << 5);
    }
    else
    {
       // When the PHY directly starts ATAPI PACKET command reception,
       // we can set bit 6 in the identify response so that host will
       // poll faster and get better perforamnce.
#ifndef IDE_PHY_NO_DIRECT_ATAPI_SUPPORT
       idf[IDE_IDENTIFY_OFFSET_GENERAL_CONFIGURATION] |= (2 << 5);  // DRQ within 50 µs
#endif
    }

    idf[IDE_IDENTIFY_OFFSET_CAPABILITIES_1] = 0x0200; // LBA supported
    idf[IDE_IDENTIFY_OFFSET_STANDARD_VERSION_MAJOR] = 0x0078; // Version ATAPI-6
    idf[IDE_IDENTIFY_OFFSET_STANDARD_VERSION_MINOR] = 0x0019; // Minor version rev 3a
    idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_SUPPORT_1] = 0x0014; // PACKET, Removable device command sets supported
    idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_SUPPORT_2] = 0x4000;
    idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_SUPPORT_3] = 0x4000;
    idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_ENABLED_1] = 0x0014;
    idf[IDE_IDENTIFY_OFFSET_BYTE_COUNT_ZERO] = m_devconfig.max_blocksize; // Number of bytes transferred when bytes_req = 0

    // Diagnostics results
    if (m_devconfig.dev_index == 0)
    {
        idf[IDE_IDENTIFY_OFFSET_HARDWARE_RESET_RESULT] = 0x4009; // Device 0 passed diagnostics
        if (phycfg->enable_dev1_zeros)
        {
            idf[IDE_IDENTIFY_OFFSET_HARDWARE_RESET_RESULT] |= (1 << 6); // Device 0 responds for device 1
        }
        else
        {
            idf[IDE_IDENTIFY_OFFSET_HARDWARE_RESET_RESULT] |= 0x30; // Device 1 detected
        }
    }
    else
    {
        idf[IDE_IDENTIFY_OFFSET_HARDWARE_RESET_RESULT] = 0x4900; // Device 1 passed diagnostics
    }

    // Supported PIO modes
    if (m_devconfig.supports_iordy) idf[IDE_IDENTIFY_OFFSET_CAPABILITIES_1] |= (1 << 11);
    idf[IDE_IDENTIFY_OFFSET_PIO_MODE_ATA1] = (m_devconfig.max_pio_mode << 8);
    idf[IDE_IDENTIFY_OFFSET_MODE_INFO_VALID] |= 0x02; // PIO support word valid
    idf[IDE_IDENTIFY_OFFSET_MODEINFO_PIO] = (m_devconfig.max_pio_mode >= 3) ? 1 : 0; // PIO3 supported?
    idf[IDE_IDENTIFY_OFFSET_PIO_CYCLETIME_MIN] =   ide_min_pio_cycle_time(m_atapi_state.pio_mode, false);
    idf[IDE_IDENTIFY_OFFSET_PIO_CYCLETIME_IORDY] = ide_min_pio_cycle_time(m_atapi_state.pio_mode, true); // With IORDY

    // Supported Single word and Multiword DMA modes
    identify_swdma_modes(idf, m_devconfig.max_swdma_mode, m_atapi_state.swdma_mode);
    identify_mwdma_modes(idf, m_devconfig.max_mwdma_mode, m_atapi_state.mwdma_mode);
    if (m_devconfig.max_swdma_mode >= 0 || m_devconfig.max_mwdma_mode >= 0)
    {
        idf[IDE_IDENTIFY_OFFSET_CAPABILITIES_1] |= (1 << 8); // DMA supported
    }

    // Supported UDMA modes
    idf[IDE_IDENTIFY_OFFSET_MODE_INFO_VALID] |= 0x04; // UDMA support word valid
    if (m_devconfig.max_udma_mode >= 0)
    {
        idf[IDE_IDENTIFY_OFFSET_CAPABILITIES_1] |= (1 << 8);

        // Bitmask of supported UDMA modes
        idf[IDE_IDENTIFY_OFFSET_MODEINFO_ULTRADMA] = (2 << m_devconfig.max_udma_mode) - 1;
        if (m_atapi_state.udma_mode >= 0)
        {
            // Active UDMA mode
            idf[IDE_IDENTIFY_OFFSET_MODEINFO_ULTRADMA] |= (1 << (8 + m_atapi_state.udma_mode));
        }
    }
}

// Responds with 512 bytes of identification data
bool IDEATAPIDevice::cmd_identify_packet_device(ide_registers_t *regs)
{
    uint16_t idf[256] = {0};
    atapi_identify_packet_device_response(idf);

    // Calculate checksum
    // See 8.15.61 Word 255: Integrity word
    uint8_t checksum = 0xA5;
    for (int i = 0; i < 255; i++)
    {
        checksum += (idf[i] & 0xFF) + (idf[i] >> 8);
    }
    checksum = -checksum;
    idf[IDE_IDENTIFY_OFFSET_INTEGRITY_WORD] = ((uint16_t)checksum << 8) | 0xA5;

    ide_phy_start_write(sizeof(idf));
    ide_phy_write_block((uint8_t*)idf, sizeof(idf));

    uint32_t start = millis();
    while (!ide_phy_is_write_finished())
    {
        if ((uint32_t)(millis() - start) > 10000)
        {
            logmsg("IDEATAPIDevice::cmd_identify_packet_device() response write timeout");
            ide_phy_print_debug();
            ide_phy_stop_transfers();
            return false;
        }
    }

    // This is a hack to get the blue and white G3 CD-ROM OS 9.2.1 boot CD emulation working
    // 64 NOPs was hit and miss 128 seems to work solidly
    for(uint8_t i = 0; i < 128; i++)
        asm("nop;");

    regs->error = 0;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDEATAPIDevice::cmd_packet(ide_registers_t *regs)
{
    // Host gives limit to bytecount in responses
    m_atapi_state.data_state = ATAPI_DATA_IDLE;
    m_atapi_state.bytes_req = regs->lba_mid | ((uint16_t)regs->lba_high << 8);
    m_atapi_state.dma_requested = regs->feature & 0x01;
    m_atapi_state.crc_errors = 0;

    if (m_atapi_state.dma_requested && m_atapi_state.udma_mode < 0 && m_atapi_state.mwdma_mode < 0 &&
        m_atapi_state.swdma_mode < 0)
    {
        // JM20337 uses UDMA without selecting a mode.
        // force_dma_mode = none requires the host to select a DMA mode with SET FEATURES first.
        if (m_devconfig.max_udma_mode >= 0 && !m_devconfig.force_dma_none)
        {
            dbgmsg("---- Host requested DMA transfer while DMA mode is not selected, enabling UDMA0!");
            m_atapi_state.udma_mode = 0;
        }
        else
        {
            // Older systems like the FMV-TOWNS may not set the feature register before a packet command
            // possibly leaving DMA requested even though no DMA mode has been enabled. In this case
            // disable the dma_requested
            m_atapi_state.dma_requested = false;
        }

    }

    if (m_atapi_state.bytes_req == 0)
    {
        // "the host should not set the byte count limit to zero. If the host sets the byte count limit to
        // zero, the contents of IDENTIFY PACKET DEVICE word 125 determines the expected behavior"
        m_atapi_state.bytes_req = m_devconfig.max_blocksize;
    }

#ifdef IDE_PHY_NO_DIRECT_ATAPI_SUPPORT
    // Check if PHY has already received command
    if (!ide_phy_can_read_block() && (regs->status & IDE_STATUS_BSY))
    {
        dbgmsg("-- Starting ATAPI PACKET command read");
        // Report ready to receive command, keep BSY still high
        regs->sector_count = ATAPI_SCOUNT_IS_CMD; // Command transfer to device
        ide_phy_set_regs(regs);

        // Start the data transfer and clear BSY
        ide_phy_start_read(12);
    }
#endif

    uint32_t start = millis();
    while (!ide_phy_can_read_block())
    {
        if ((uint32_t)(millis() - start) > 10000)
        {
            logmsg("IDEATAPIDevice::cmd_packet() command read timeout");
            ide_phy_print_debug();
            ide_phy_stop_transfers();
            return false;
        }

        if (ide_phy_is_command_interrupted())
        {
            dbgmsg("IDEATAPIDevice::cmd_packet() interrupted");
            ide_phy_print_debug();
            ide_phy_stop_transfers();
            return false;
        }
    }

    uint8_t cmdbuf[12] = {0};
    ide_phy_read_block(cmdbuf, sizeof(cmdbuf));

    dbgmsg("-- ATAPI command: ", get_atapi_command_name(cmdbuf[0]), " ", bytearray(cmdbuf, 12));

    return handle_atapi_command_wrapper(cmdbuf);
}

bool IDEATAPIDevice::cmd_device_reset(ide_registers_t *regs)
{
    regs->device &= IDE_DEVICE_DEV; // clear all bits except dev
    regs->error &= ~IDE_ERROR_EXEC_DEV_DIAG_DEV1_FAIL; // clear bit 7
    fill_device_signature(regs);
    regs->status &= IDE_STATUS_IDX; // clear bits BSY, 6,5,4,2,0
    ide_phy_set_regs(regs);
    return true;
}

bool IDEATAPIDevice::cmd_flush_cache(ide_registers_t *regs)
{
    /// stub out flush cache command, just return success
    regs->error = 0;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDEATAPIDevice::cmd_idle(ide_registers_t *regs)
{
    if (regs->command == IDE_CMD_IDLE_97H || regs->command == IDE_CMD_IDLE_E3H)
    {
        dbgmsg("Idle command is a stub, timeout value of ", regs->sector_count, " ignored. Signaling INTRQ and device ready");
    }
    else
    {
        dbgmsg("Idle immediate command is a stub, signaling INTRQ and device ready");
    }
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDEATAPIDevice::cmd_check_power_mode(ide_registers_t *regs)
{
    regs->sector_count = 0xFF; // Result value
    dbgmsg("Check Power Mode command is a stub, always reports as Active mode or Idle mode (0xFF)");
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDEATAPIDevice::cmd_unsupported(ide_registers_t *regs)
{
    dbgmsg("-- ATAPI does not support this ATA command (DEV", m_devconfig.dev_index, ")");
    regs->error = IDE_ERROR_ABORT;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
    return true;
}

bool IDEATAPIDevice::cmd_stubbed(ide_registers_t *regs)
{
    dbgmsg("-- ATA command stubbed (ATAPI DEV", m_devconfig.dev_index, ")");
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

// Set the packet device signature values to PHY registers
// See T13/1410D revision 3a section 9.12 Signature and persistence
bool IDEATAPIDevice::set_device_signature(ide_registers_t *regs, uint8_t error, bool was_reset)
{
    ide_registers_t local_regs = {};
    if (regs == nullptr)
    {
        regs = &local_regs;
        ide_phy_get_regs(regs);
    }


    regs->error = error;
    fill_device_signature(regs);

    if (was_reset)
    {
        regs->error = 1; // Diagnostics ok
        regs->status = 0;
    }

    // We might not be the currently selected device, so specify index when
    // setting the registers.
    ide_phy_set_regs(regs, m_devconfig.dev_index);

    if (!was_reset)
    {
        // Command complete
        if (error == IDE_ERROR_ABORT)
            ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC| IDE_STATUS_ERR);
        else
            ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);

    }

    return true;
}

// Set the packet device signature values to PHY registers
// See T13/1410D revision 3a section 9.12 Signature and persistence
void IDEATAPIDevice::fill_device_signature(ide_registers_t *regs)
{
    regs->lba_low = 0x01;
    regs->lba_mid = 0x14;
    regs->lba_high = 0xEB;
    regs->sector_count = 0x01;
}

void IDEATAPIDevice::loaded_new_media()
{
    m_atapi_state.unit_attention = true;
    m_atapi_state.unit_attention_sense_asc = ATAPI_ASC_MEDIUM_CHANGE;
    m_removable.ejected = false;
    set_not_ready(true);

    // Media is now loaded, so any pending deferred load has been satisfied.
    m_removable.is_load_deferred = false;
    g_StatusController.SetIsDeferred(false);

    char filename[MAX_FILE_PATH + 1];
    if (m_image && m_image->get_image_name(filename, sizeof(filename)))
    {
        logmsg(get_type_name(), " loading media: \"", filename, "\"");
    }
}

void IDEATAPIDevice::eject_then_load_new_media()
{
    loaded_new_media();
}

void IDEATAPIDevice::set_loaded_without_media(bool no_media)
{
    m_removable.loaded_without_media = no_media;
    if (no_media)
    {
        m_removable.ejected = true;
    }
}

bool IDEATAPIDevice::atapi_send_data(const uint8_t *data, size_t blocksize, size_t num_blocks)
{
    // Report data for command responses
    dbgmsg("---- ATAPI send ", (int)num_blocks, "x", (int)blocksize, " bytes: ",
        bytearray((const uint8_t*)data, blocksize * num_blocks));

    size_t max_blocksize = std::min<size_t>(m_devconfig.max_blocksize, m_atapi_state.bytes_req);
    if (max_blocksize > 1)
    {
        // Data is transferred as 16-bit words, only the last block may have an odd length
        max_blocksize &= ~(size_t)1;
    }

    for (size_t i = 0; i < num_blocks; i++)
    {
        size_t sent = 0;
        while (sent + max_blocksize < blocksize)
        {
            // Send smaller pieces when max block size exceeded
            if (!atapi_send_data_block(data + blocksize * i + sent, max_blocksize))
            {
                return false;
            }

            sent += max_blocksize;
        }

        // Send rest as single block (common case)
        if (!atapi_send_data_block(data + blocksize * i + sent, blocksize - sent))
        {
            return false;
        }
    }

    return atapi_send_wait_finish();
}

ssize_t IDEATAPIDevice::atapi_send_data_async(const uint8_t *data, size_t blocksize, size_t num_blocks)
{
    if (m_atapi_state.data_state == ATAPI_DATA_WRITE &&
        blocksize == m_atapi_state.blocksize &&
        m_devconfig.block_read_delay_us <= 0)
    {
        // Fast path, transfer size has already been set up
        size_t blocks_sent = 0;
        while (blocks_sent < num_blocks && ide_phy_can_write_block())
        {
            ide_phy_write_block(data, blocksize);
            data += blocksize;
            blocks_sent++;
        }

        if (blocks_sent == 0)
        {
            if (ide_phy_is_command_interrupted())
            {
                dbgmsg("atapi_send_data_async(): interrupted");
                return -1;
            }
        }

        return blocks_sent;
    }

    size_t max_blocksize = std::min<size_t>(m_devconfig.max_blocksize, m_atapi_state.bytes_req);
    if (blocksize > max_blocksize)
    {
        dbgmsg("-- atapi_send_data_async(): Block size ", (int)blocksize, " exceeds limit ", (int)max_blocksize,
               ", using atapi_send_data() instead");

        if (atapi_send_data(data, blocksize, num_blocks))
        {
            return num_blocks;
        }
        else
        {
            return -1;
        }
    }
    else
    {
        // Start transmission of first data block
        if (atapi_send_data_block(data, blocksize))
        {
            return 1;
        }
        else
        {
            return -1;
        }
    }
}

bool IDEATAPIDevice::atapi_send_data_is_ready(size_t blocksize)
{
    if (m_atapi_state.data_state != ATAPI_DATA_WRITE
        || blocksize != m_atapi_state.blocksize)
    {
        // Start of transfer or switch of block size
        return ide_phy_is_write_finished();
    }
    else
    {
        // Continuation of transfer
        return ide_phy_can_write_block();
    }
}

bool IDEATAPIDevice::atapi_send_data_block(const uint8_t *data, uint16_t blocksize)
{
    // dbgmsg("---- Send data block ", (uint32_t)data, " ", (int)blocksize, " udma_mode:", m_atapi_state.udma_mode);

    if (m_atapi_state.data_state != ATAPI_DATA_WRITE
        || blocksize != m_atapi_state.blocksize)
    {
        atapi_send_wait_finish();
        m_atapi_state.blocksize = blocksize;
        m_atapi_state.data_state = ATAPI_DATA_WRITE;

        // Set number bytes to transfer to registers
        ide_registers_t regs = {};
        ide_phy_get_regs(&regs);
        regs.status = IDE_STATUS_BSY;
        regs.sector_count = ATAPI_SCOUNT_TO_HOST; // Data transfer to host
        regs.lba_mid = (uint8_t)blocksize;
        regs.lba_high = (uint8_t)(blocksize >> 8);
        ide_phy_set_regs(&regs);

        // Start data transfer
        int udma_mode = (m_atapi_state.dma_requested ? m_atapi_state.udma_mode : -1);
        int mwdma_mode = (m_atapi_state.dma_requested ? m_atapi_state.mwdma_mode : -1);
        int swdma_mode = (m_atapi_state.dma_requested ? m_atapi_state.swdma_mode : -1);
        ide_phy_start_write(blocksize, udma_mode, mwdma_mode, swdma_mode);
        ide_phy_write_block(data, blocksize);
    }
    else
    {
        // Add block to existing transfer
        uint32_t start = millis();
        while (!ide_phy_can_write_block())
        {
            platform_poll();
            if ((uint32_t)(millis() - start) > 10000)
            {
                logmsg("IDEATAPIDevice::atapi_send_data_block() data write timeout");
                ide_phy_print_debug();
                return false;
            }
            if (ide_phy_is_command_interrupted())
            {
                dbgmsg("IDEATAPIDevice::atapi_send_data_block() interrupted");
                ide_phy_print_debug();
                return false;
            }
        }

        ide_phy_write_block(data, blocksize);
    }

    if (m_devconfig.block_read_delay_us > 0)
    {
        atapi_send_wait_finish();
        delayMicroseconds(m_devconfig.block_read_delay_us);
    }

    return true;
}

bool IDEATAPIDevice::atapi_send_wait_finish()
{
    // Wait for transfer to finish
    uint32_t start = millis();
    while (!ide_phy_is_write_finished())
    {
        platform_poll();
        if ((uint32_t)(millis() - start) > 10000)
        {
            logmsg("IDEATAPIDevice::atapi_send_wait_finish() data write timeout");
            ide_phy_print_debug();
            return false;
        }

        if (ide_phy_is_command_interrupted())
        {
            dbgmsg("IDEATAPIDevice::atapi_send_wait_finish() interrupted");
            ide_phy_print_debug();
            return false;
        }
    }

    // Check for any CRC errors
    ide_phy_stop_transfers(&m_atapi_state.crc_errors);

    return true;
}

bool IDEATAPIDevice::atapi_recv_data(uint8_t *data, size_t blocksize, size_t num_blocks)
{
    size_t phy_max_blocksize = m_devconfig.max_blocksize;
    size_t max_blocksize = std::min<size_t>(phy_max_blocksize, m_atapi_state.bytes_req);
    if (blocksize > max_blocksize)
    {
        // Have to split the blocks for phy
        size_t split = (blocksize + max_blocksize - 1) / max_blocksize;
        assert(blocksize % split == 0);
        blocksize /= split;
        num_blocks *= split;
    }
    else
    {
        // Combine blocks for better performance
        while (blocksize * 2 <= max_blocksize && (num_blocks & 1) == 0)
        {
            blocksize *= 2;
            num_blocks >>= 1;
        }
    }

    // Set number bytes to transfer to registers
    ide_registers_t regs = {};
    ide_phy_get_regs(&regs);
    regs.status = IDE_STATUS_BSY;
    regs.sector_count = 0; // Data transfer to device
    regs.lba_mid = (uint8_t)blocksize;
    regs.lba_high = (uint8_t)(blocksize >> 8);
    ide_phy_set_regs(&regs);

    // Start data transfer for first block
    int udma_mode = (m_atapi_state.dma_requested ? m_atapi_state.udma_mode : -1);
    int mwdma_mode = (m_atapi_state.dma_requested ? m_atapi_state.mwdma_mode : -1);
    int swdma_mode = (m_atapi_state.dma_requested ? m_atapi_state.swdma_mode : -1);
    ide_phy_start_read(blocksize, udma_mode, mwdma_mode, swdma_mode);

    // Receive blocks
    for (size_t i = 0; i < num_blocks; i++)
    {
        uint32_t start = millis();
        while (!ide_phy_can_read_block())
        {
            if ((uint32_t)(millis() - start) > 10000)
            {
                logmsg("IDEATAPIDevice::atapi_recv_data read timeout on block ", (int)(i + 1), "/", (int)num_blocks);
                ide_phy_print_debug();
                ide_phy_stop_transfers();
                return false;
            }

            if (ide_phy_is_command_interrupted())
            {
                dbgmsg("IDEATAPIDevice::atapi_recv_data() interrupted");
                ide_phy_print_debug();
                return false;
            }
        }

        if (m_devconfig.block_write_delay_us > 0)
        {
            delayMicroseconds(m_devconfig.block_write_delay_us);
        }

        // Read out previous block
        bool continue_transfer = (i + 1 < num_blocks);
        ide_phy_read_block(data + blocksize * i, blocksize, continue_transfer);
    }

    ide_phy_stop_transfers(&m_atapi_state.crc_errors);
    if (m_atapi_state.crc_errors > 0)
    {
        // Return false to stop writing incorrect data to drive
        logmsg("IDEATAPIDevice::atapi_recv_data UDMA checksum or Multiword DMA errors: ", (int)m_atapi_state.crc_errors);
        return false;
    }

    return true;
}

bool IDEATAPIDevice::atapi_recv_data_block(uint8_t *data, uint16_t blocksize)
{
    // Set number bytes to transfer to registers
    ide_registers_t regs = {};
    ide_phy_get_regs(&regs);
    regs.status = IDE_STATUS_BSY;
    regs.sector_count = 0; // Data transfer to device
    regs.lba_mid = (uint8_t)blocksize;
    regs.lba_high = (uint8_t)(blocksize >> 8);
    ide_phy_set_regs(&regs);

    // Start data transfer
    int udma_mode = (m_atapi_state.dma_requested ? m_atapi_state.udma_mode : -1);
    int mwdma_mode = (m_atapi_state.dma_requested ? m_atapi_state.mwdma_mode : -1);
    int swdma_mode = (m_atapi_state.dma_requested ? m_atapi_state.swdma_mode : -1);
    ide_phy_start_read(blocksize, udma_mode, mwdma_mode, swdma_mode);

    uint32_t start = millis();
    while (!ide_phy_can_read_block())
    {
        if ((uint32_t)(millis() - start) > 10000)
        {
            logmsg("IDEATAPIDevice::atapi_recv_data_block(", (int)blocksize, ") read timeout");
            ide_phy_print_debug();
            ide_phy_stop_transfers();
            return false;
        }

        if (ide_phy_is_command_interrupted())
        {
            dbgmsg("IDEATAPIDevice::atapi_recv_data_block() interrupted");
            ide_phy_print_debug();
            return false;
        }
    }

    if (m_devconfig.block_write_delay_us > 0)
    {
        delayMicroseconds(m_devconfig.block_write_delay_us);
    }

    ide_phy_read_block(data, blocksize);

    ide_phy_stop_transfers(&m_atapi_state.crc_errors);
    if (m_atapi_state.crc_errors > 0)
    {
        // Return false to stop writing incorrect data to drive
        logmsg("IDEATAPIDevice::atapi_recv_data UDMA checksum or Multiword DMA errors: ", (int)m_atapi_state.crc_errors);
        return false;
    }
    return true;
}

bool IDEATAPIDevice::handle_atapi_command_wrapper(const uint8_t *cmd)
{
    // A buffered SD card write may have failed in the background since the last command.
    // Report it on this command instead of running it (SPC deferred error), except on
    // commands that report device state: REQUEST SENSE returns it as its sense data.
    check_write_buffer_failures();
    if (m_write_buffer_error.pending &&
        cmd[0] != ATAPI_CMD_INQUIRY &&
        cmd[0] != ATAPI_CMD_REQUEST_SENSE &&
        cmd[0] != ATAPI_CMD_GET_EVENT_STATUS_NOTIFICATION)
    {
        return atapi_deferred_error();
    }

        // These command bypass unit attention
    switch (cmd[0])
    {
        case ATAPI_CMD_TEST_UNIT_READY: return atapi_test_unit_ready(cmd);
        case ATAPI_CMD_INQUIRY:         return atapi_inquiry(cmd);
        case ATAPI_CMD_REQUEST_SENSE:   return atapi_request_sense(cmd);
        case ATAPI_CMD_GET_EVENT_STATUS_NOTIFICATION: return atapi_get_event_status_notification(cmd);
        case ATAPI_CMD_START_STOP_UNIT: return atapi_start_stop_unit(cmd);
    }

    if (m_atapi_state.not_ready)
    {
        m_atapi_state.not_ready = false;
        return atapi_cmd_not_ready_error();
    }

    if (m_atapi_state.unit_attention && m_atapi_state.unit_attention_reported)
    {
        // Unit attention condition has already been reported, clear it now
        m_atapi_state.unit_attention = false;
        m_atapi_state.unit_attention_reported = false;
        m_atapi_state.unit_attention_sense_asc = ATAPI_ASC_NO_ASC;
    }

    if (m_atapi_state.unit_attention)
    {
        m_atapi_state.unit_attention_reported = true;
        return atapi_cmd_error(ATAPI_SENSE_UNIT_ATTENTION, m_atapi_state.unit_attention_sense_asc);
    }
    else
    {
        // unit attention reported should always be false if unit attention is false, but clear it just in case
        m_atapi_state.unit_attention_reported = false;
    }

    return handle_atapi_command(cmd);

}
bool IDEATAPIDevice::handle_atapi_command(const uint8_t *cmd)
{
    switch (cmd[0])
    {
        case ATAPI_CMD_LOAD_UNLOAD_MEDIUM: return atapi_load_unload_medium(cmd);
        case ATAPI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL: return atapi_prevent_allow_removal(cmd);
        case ATAPI_CMD_MODE_SENSE6:     return atapi_mode_sense(cmd);
        case ATAPI_CMD_MODE_SENSE10:    return atapi_mode_sense(cmd);
        case ATAPI_CMD_MODE_SELECT6:    return atapi_mode_select(cmd);
        case ATAPI_CMD_MODE_SELECT10:   return atapi_mode_select(cmd);
        case ATAPI_CMD_GET_CONFIGURATION: return atapi_get_configuration(cmd);
        case ATAPI_CMD_READ_CAPACITY:   return atapi_read_capacity(cmd);
        case ATAPI_CMD_READ6:           return atapi_read(cmd);
        case ATAPI_CMD_READ10:          return atapi_read(cmd);
        case ATAPI_CMD_READ12:          return atapi_read(cmd);
        case ATAPI_CMD_WRITE6:          return atapi_write(cmd);
        case ATAPI_CMD_WRITE10:         return atapi_write(cmd);
        case ATAPI_CMD_WRITE12:         return atapi_write(cmd);
        case ATAPI_CMD_WRITE_AND_VERIFY10: return atapi_write(cmd);
        case ATAPI_CMD_SYNCHRONIZE_CACHE: return atapi_synchronize_cache(cmd);
        case ATAPI_CMD_ATA_PASSTHROUGH:
            dbgmsg("-- Unimplemented ATAPI command ", get_atapi_command_name(cmd[0]));
            return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_INVALID_CMD);

        default:
            logmsg("-- WARNING: Unsupported ATAPI command ", get_atapi_command_name(cmd[0]));
            return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_INVALID_CMD);
    }
}

static const char *atapi_sense_to_str(uint8_t sense_key)
{
    switch (sense_key)
    {
        case ATAPI_SENSE_NO_SENSE:          return "NO_SENSE";
        case ATAPI_SENSE_RECOVERED:         return "RECOVERED";
        case ATAPI_SENSE_NOT_READY:         return "NOT_READY";
        case ATAPI_SENSE_MEDIUM_ERROR:      return "MEDIUM_ERROR";
        case ATAPI_SENSE_HARDWARE_ERROR:    return "HARDWARE_ERROR";
        case ATAPI_SENSE_ILLEGAL_REQ:       return "ILLEGAL_REQ";
        case ATAPI_SENSE_UNIT_ATTENTION:    return "UNIT_ATTENTION";
        case ATAPI_SENSE_DATA_PROTECT:      return "DATA_PROTECT";
        case ATAPI_SENSE_ABORTED_CMD:       return "ABORTED_CMD";
        case ATAPI_SENSE_MISCOMPARE:        return "MISCOMPARE";
        default:                            return "UNKNOWN_SENSE";
    }
}

bool IDEATAPIDevice::atapi_cmd_not_ready_error()
{
    return atapi_cmd_error(ATAPI_SENSE_NOT_READY, ATAPI_ASC_NO_MEDIUM);
}

bool IDEATAPIDevice::atapi_cmd_error(uint8_t sense_key, uint16_t sense_asc)
{
    if (ide_phy_is_command_interrupted())
    {
        // Avoid messing up state related to new command
        return true;
    }

    if (m_atapi_state.data_state == ATAPI_DATA_WRITE)
    {
        ide_phy_stop_transfers();
    }

    if (sense_key == ATAPI_SENSE_UNIT_ATTENTION)
    {
        dbgmsg("-- Reporting UNIT_ATTENTION condition after reset/medium change (ASC:", sense_asc, ")");
    }
    else
    {
        dbgmsg("-- ATAPI error: ", sense_key, " ", sense_asc, " (", atapi_sense_to_str(sense_key), ")");
    }

    m_atapi_state.sense_key = sense_key;
    m_atapi_state.sense_asc = sense_asc;
    m_atapi_state.sense_deferred = false;
    m_atapi_state.data_state = ATAPI_DATA_IDLE;

    ide_registers_t regs = {};
    ide_phy_get_regs(&regs);
    regs.error = IDE_ERROR_ABORT | (sense_key << 4);
    regs.sector_count = ATAPI_SCOUNT_IS_CMD | ATAPI_SCOUNT_TO_HOST;
    regs.lba_mid = 0xFE;
    regs.lba_high = 0xFF;
    ide_phy_set_regs(&regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC |  IDE_STATUS_ERR);

    return true;
}

bool IDEATAPIDevice::atapi_cmd_ok()
{
    if (ide_phy_is_command_interrupted())
    {
        // Avoid messing up state related to new command
        return true;
    }

    if (m_atapi_state.crc_errors > 0)
    {
        logmsg("-- Detected ", m_atapi_state.crc_errors, " CRC errors during transfer, reporting error to host");
        return atapi_cmd_error(ATAPI_SENSE_HARDWARE_ERROR, ATAPI_ASC_CRC_ERROR);
    }

    dbgmsg("-- ATAPI success");

    if (!m_atapi_state.unit_attention)
    {
        m_atapi_state.sense_key = ATAPI_SENSE_NO_SENSE;
        m_atapi_state.sense_asc = ATAPI_ASC_NO_ASC;
        m_atapi_state.sense_deferred = false;
    }

    m_atapi_state.data_state = ATAPI_DATA_IDLE;

    ide_registers_t regs = {};
    ide_phy_get_regs(&regs);
    regs.error = 0;
    regs.sector_count = ATAPI_SCOUNT_IS_CMD | ATAPI_SCOUNT_TO_HOST;
    regs.lba_mid = 0xFE;
    regs.lba_high = 0xFF;
    ide_phy_set_regs(&regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);

    return true;
}

bool IDEATAPIDevice::atapi_test_unit_ready(const uint8_t *cmd)
{
    // Progressively clear not ready then unit attention states to make device ready again
    m_atapi_state.sense_key = ATAPI_SENSE_NO_SENSE;
    m_atapi_state.sense_asc = ATAPI_ASC_NO_ASC;

    if (m_atapi_state.not_ready)
    {
        m_atapi_state.not_ready = false;
        return atapi_cmd_not_ready_error();
    }

    if (m_devinfo.removable 
        && m_removable.ejected 
        && m_removable.reinsert_media_after_eject 
        && !is_loaded_without_media())
    {
        if (insert_next_media(m_image))
        {
            // insert_next_media will set m_atapi_state.unit_attention to true to error for the next ATAPI command
            // But since insert_next_media was called in atapi_test_unit_ready, immediately send
            // a unit attention error for media change and disabled unit_attention be called on the next command
            if (m_atapi_state.not_ready)
            {
                m_atapi_state.unit_attention = true;
                m_atapi_state.unit_attention_sense_asc = ATAPI_ASC_MEDIUM_CHANGE;
                return atapi_cmd_not_ready_error();
            }
            else
            {
                m_atapi_state.unit_attention = false;
                return atapi_cmd_error(ATAPI_SENSE_UNIT_ATTENTION, ATAPI_ASC_MEDIUM_CHANGE);
            }
        }
    }

    if (!is_medium_present())
    {
        return atapi_cmd_not_ready_error();
    }

    // Service Unit Attention state last, in case of device was ejected before
    // Test Unit Ready was issued to clear the Unit Attention state
    if (m_atapi_state.unit_attention)
    {
        m_atapi_state.unit_attention = false;
        uint16_t asc = m_atapi_state.unit_attention_sense_asc;
        m_atapi_state.unit_attention_sense_asc = ATAPI_ASC_NO_ASC;
        return atapi_cmd_error(ATAPI_SENSE_UNIT_ATTENTION, asc);
    }

    return atapi_cmd_ok();
}

bool IDEATAPIDevice::atapi_start_stop_unit(const uint8_t *cmd)
{
    uint8_t cmd_eject = *(cmd + ATAPI_START_STOP_EJT_OFFSET);
    if ((ATAPI_START_STOP_PWR_CON_MASK & cmd_eject) == 0 &&
        (ATAPI_START_STOP_LOEJ & cmd_eject) != 0)
    {
        // Eject condition
        if ((ATAPI_START_STOP_START & cmd_eject) == 0)
        {
            if (m_removable.prevent_removable)
            {
                if (is_medium_present())
                    return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_MEDIUM_REMOVAL_PREVENTED);
                else
                    return atapi_cmd_error(ATAPI_SENSE_NOT_READY, ATAPI_ASC_MEDIUM_REMOVAL_PREVENTED);
            }
            else
                eject_media();
        }
        // Load condition
        else
        {
            insert_next_media(m_image);
        }
    }
    return atapi_cmd_ok();

}

bool IDEATAPIDevice::atapi_load_unload_medium(const uint8_t *cmd)
{
    uint8_t slot = cmd[8];

    if (slot != 0)
    {
        return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_NO_MEDIUM);
    }

    // cmd[4] works the same as with start_stop_unit().
    return atapi_start_stop_unit(cmd);
}

bool IDEATAPIDevice::atapi_prevent_allow_removal(const uint8_t *cmd)
{
    m_removable.prevent_removable = cmd[4] & 1;
    m_removable.prevent_persistent = cmd[4] & 2;
    dbgmsg("-- Host requested prevent=", (int)m_removable.prevent_removable, " persistent=", (int)m_removable.prevent_persistent);

    if (!m_removable.ignore_prevent_removal)
    {
        g_StatusController.SetIsPreventRemovable(m_removable.prevent_removable);
    }
    return atapi_cmd_ok();
}

bool IDEATAPIDevice::atapi_inquiry(const uint8_t *cmd)
{
    uint8_t req_bytes = cmd[4];
    uint8_t inquiry[36] = {0};
    uint8_t count = 36;
    inquiry[ATAPI_INQUIRY_OFFSET_TYPE] = m_devinfo.devtype;
    inquiry[ATAPI_INQUIRY_REMOVABLE_MEDIA] = m_devinfo.removable ? 0x80 : 0;
    inquiry[ATAPI_INQUIRY_ATAPI_VERSION] = 0x21;
    inquiry[ATAPI_INQUIRY_EXTRA_LENGTH] = count - 5;
    memcpy(&inquiry[ATAPI_INQUIRY_VENDOR], m_devinfo.atapi_vendor, 8);
    memcpy(&inquiry[ATAPI_INQUIRY_PRODUCT], m_devinfo.atapi_product, 16);
    memcpy(&inquiry[ATAPI_INQUIRY_REVISION], m_devinfo.atapi_version, 4);

    if (req_bytes < count) count = req_bytes;
    atapi_send_data(inquiry, count);

    if (m_removable.reinsert_media_on_inquiry && !is_loaded_without_media())
    {
        insert_next_media(m_image);
    }

    return atapi_cmd_ok();
}

bool IDEATAPIDevice::atapi_mode_sense(const uint8_t *cmd)
{
    uint8_t page_ctrl, page_idx;
    uint16_t req_bytes;
    if (cmd[0] == ATAPI_CMD_MODE_SENSE6)
    {
        page_ctrl = cmd[2] >> 6;
        page_idx = cmd[2] & 0x3F;
        req_bytes = cmd[4];
    }
    else if (cmd[0] == ATAPI_CMD_MODE_SENSE10)
    {
        page_ctrl = cmd[2] >> 6;
        page_idx = cmd[2] & 0x3F;
        req_bytes = parse_be16(&cmd[7]);
    }
    else
    {
        assert(false);
    }

    uint8_t *resp = m_buffer.bytes + 8; // Reserve space for mode parameter header
    size_t max_bytes = sizeof(m_buffer) - 8;
    size_t resp_bytes = 0;

    if (page_idx != 0x3F)
    {
        // Request single page
        resp_bytes += atapi_get_mode_page(page_ctrl, page_idx, &resp[resp_bytes], max_bytes - resp_bytes);
        dbgmsg("-- Request page ", page_idx, ", response length ", (int)resp_bytes);
    }
    else
    {
        // Request all pages
        for (int i = 0x01; i < 0x3F && resp_bytes < max_bytes; i++)
        {
            resp_bytes += atapi_get_mode_page(page_ctrl, i, &resp[resp_bytes], max_bytes - resp_bytes);
        }
        resp_bytes += atapi_get_mode_page(page_ctrl, 0, &resp[resp_bytes], max_bytes - resp_bytes);
        dbgmsg("-- Request all pages, response length ", (int)resp_bytes);
    }

    // Fill in mode parameter header
    resp_bytes += 8;
    uint8_t *hdr = m_buffer.bytes;
    memset(hdr, 0, 8);
    write_be16(&hdr[0], resp_bytes - 2);
    hdr[2] = m_devinfo.medium_type;

    if (resp_bytes > req_bytes) resp_bytes = req_bytes;
    atapi_send_data(m_buffer.bytes, resp_bytes);

    return atapi_cmd_ok();
}

bool IDEATAPIDevice::atapi_mode_select(const uint8_t *cmd)
{
    bool save_pages;
    uint16_t paramLength;

    if (cmd[0] == ATAPI_CMD_MODE_SELECT6)
    {
        save_pages = cmd[1] & 1;
        paramLength = cmd[4];
    }
    else if (cmd[0] == ATAPI_CMD_MODE_SELECT10)
    {
        save_pages = cmd[1] & 1;
        paramLength = parse_be16(&cmd[7]);
    }
    else
    {
        assert(false);
    }

    dbgmsg("-- MODE SELECT, save pages: ", (int)save_pages, ", paramLength ", (int)paramLength);

    uint8_t *buf = m_buffer.bytes;
    if (paramLength > sizeof(m_buffer))
    {
        return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_PARAMETER_LENGTH_ERROR);
    }

    if (!atapi_recv_data_block(buf, paramLength))
    {
        dbgmsg("-- Failed to read parameter list");
        return atapi_cmd_error(ATAPI_SENSE_ABORTED_CMD, 0);
    }

    // Skip the mode parameter header and the block descriptors
    size_t offset;
    if (cmd[0] == ATAPI_CMD_MODE_SELECT6)
    {
        offset = 4 + (paramLength >= 4 ? buf[3] : 0);
    }
    else
    {
        offset = 8 + (paramLength >= 8 ? parse_be16(&buf[6]) : 0);
    }

    while (offset + 2 <= paramLength)
    {
        const uint8_t *page = &m_buffer.bytes[offset];
        uint8_t page_idx = page[0] & 0x3F;
        uint8_t page_ctrl = page[0] >> 6;
        uint16_t datalength = page[1] + 2;
        if (offset + datalength > paramLength)
        {
            logmsg("-- MODE SELECT page ", page_idx, " is truncated, length ", (int)datalength,
                   " but only ", (int)(paramLength - offset), " bytes left");
            return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_PARAMETER_LENGTH_ERROR);
        }

        dbgmsg("-- Set mode page ", page_idx, ", value ", bytearray(page, datalength));
        atapi_set_mode_page(page_ctrl, page_idx, page, datalength);
        offset += datalength;
    }

    return atapi_cmd_ok();
}

bool IDEATAPIDevice::atapi_request_sense(const uint8_t *cmd)
{
    if (m_write_buffer_error.pending && !m_atapi_state.not_ready && !m_atapi_state.unit_attention &&
        m_atapi_state.sense_key == ATAPI_SENSE_NO_SENSE)
    {
        // Nothing else to report, return the failed buffered write as a deferred error
        logmsg("-- Reporting failed buffered write of command LBA ", m_write_buffer_error.lba,
               " in REQUEST SENSE data");
        m_write_buffer_error.pending = false;
        m_atapi_state.sense_key = ATAPI_SENSE_MEDIUM_ERROR;
        m_atapi_state.sense_asc = ATAPI_ASC_WRITE_ERROR_AUTO_REALLOCATION_FAILED;
        m_atapi_state.sense_deferred = true;
        m_atapi_state.sense_info = m_write_buffer_error.lba;
    }

    uint8_t sense_key =  m_atapi_state.not_ready ? ATAPI_SENSE_NOT_READY : m_atapi_state.sense_key;
    uint16_t sense_asc =  m_atapi_state.not_ready ? ATAPI_ASC_NO_MEDIUM : m_atapi_state.unit_attention ? m_atapi_state.unit_attention_sense_asc : m_atapi_state.sense_asc;
    uint8_t req_bytes = cmd[4];

    uint8_t *resp = m_buffer.bytes;
    size_t sense_length = 18;
    memset(resp, 0, sense_length);
    resp[0] = 0x80 | (sense_key != 0 ? 0x70 : 0);
    resp[2] = sense_key;
    resp[7] = sense_length - 7;
    write_be16(&resp[12], sense_asc);
    if (m_atapi_state.sense_deferred && sense_key == m_atapi_state.sense_key)
    {
        // Deferred error, Valid=1 with the start LBA of the write command that failed
        resp[0] = 0xF1;
        write_be32(&resp[3], m_atapi_state.sense_info);
    }

    if (req_bytes < sense_length) sense_length = req_bytes;
    atapi_send_data(m_buffer.bytes, sense_length);

    if (ide_phy_is_command_interrupted())
    {
        // Avoid messing up state related to new command
        return true;
    }

    if (m_atapi_state.crc_errors > 0)
    {
        logmsg("-- Detected ", m_atapi_state.crc_errors, " CRC errors during transfer, reporting error to host");
        return atapi_cmd_error(ATAPI_SENSE_HARDWARE_ERROR, ATAPI_ASC_CRC_ERROR);
    }

    dbgmsg("-- ATAPI success");

    if (!m_atapi_state.unit_attention)
    {
        m_atapi_state.sense_key = ATAPI_SENSE_NO_SENSE;
        m_atapi_state.sense_asc = ATAPI_ASC_NO_ASC;
        m_atapi_state.sense_deferred = false;
    }

    if (!m_atapi_state.not_ready && m_atapi_state.unit_attention)
    {
        m_atapi_state.unit_attention = false;
        m_atapi_state.unit_attention_sense_asc = ATAPI_ASC_NO_ASC;
        m_atapi_state.sense_key = ATAPI_SENSE_NO_SENSE;
        m_atapi_state.sense_asc = ATAPI_ASC_NO_ASC;
    }

    if (m_atapi_state.not_ready)
    {
        m_atapi_state.not_ready = false;
    }

    m_atapi_state.data_state = ATAPI_DATA_IDLE;

    ide_registers_t regs = {};
    ide_phy_get_regs(&regs);
    regs.error = 0;
    regs.sector_count = ATAPI_SCOUNT_IS_CMD | ATAPI_SCOUNT_TO_HOST;
    regs.lba_mid = 0xFE;
    regs.lba_high = 0xFF;
    ide_phy_set_regs(&regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);

    return true;
}

bool IDEATAPIDevice::atapi_get_configuration(const uint8_t *cmd)
{
    uint8_t rt = cmd[1] & 3;
    uint16_t starting_feature = parse_be16(&cmd[2]);
    uint16_t req_bytes = parse_be16(&cmd[7]);

    uint8_t *resp = m_buffer.bytes;
    size_t max_bytes = sizeof(m_buffer);
    size_t resp_bytes = 8; // Reserve space for feature header

    if (rt == ATAPI_RT_ALL)
    {
        // All supported features
        for (uint16_t i = starting_feature; i <= ATAPI_FEATURE_MAX && resp_bytes < max_bytes; i++)
        {
            resp_bytes += atapi_get_configuration(rt, i, &resp[resp_bytes], max_bytes - resp_bytes);
        }
    }
    else if (rt == ATAPI_RT_ALL_CURRENT)
    {
        // Only current features
        for (uint16_t i = starting_feature; i <= ATAPI_FEATURE_MAX && resp_bytes < max_bytes; i++)
        {
            size_t len = atapi_get_configuration(rt, i, &resp[resp_bytes], max_bytes - resp_bytes);
            if (len > 0 && (resp[resp_bytes + 2] & 1))
            {
                resp_bytes += len;
            }
        }
    }
    else if (rt == ATAPI_RT_SINGLE)
    {
        // Single feature
        resp_bytes += atapi_get_configuration(rt, starting_feature, &resp[resp_bytes], max_bytes - resp_bytes);
    }

    // Fill in feature header
    write_be32(resp, resp_bytes - 4);
    resp[4] = 0;
    resp[5] = 0;
    if (is_medium_present())
        write_be16(&resp[6], m_devinfo.current_profile);
    else
        write_be16(&resp[6], 0);

    if (resp_bytes > req_bytes) resp_bytes = req_bytes;
    atapi_send_data(m_buffer.bytes, resp_bytes);

    return atapi_cmd_ok();
}

bool IDEATAPIDevice::atapi_get_event_status_notification(const uint8_t *cmd)
{
    if (!(cmd[1] & 1))
    {
        // Async. notification is not supported
        return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_INVALID_FIELD);
    }
    else if (m_devinfo.media_status_events != ATAPI_MEDIA_EVENT_NOCHG)
    {
        // Report media status events
        uint8_t *buf = m_buffer.bytes;
        buf[0] = 0;
        buf[1] = 6; // EventDataLength
        buf[2] = 0x04; // Media status events
        buf[3] = 0x04; // Supported events
        buf[4] = m_devinfo.media_status_events;
        buf[5] = 0x01; // Power status
        buf[6] = 0; // Start slot
        buf[7] = 0; // End slot
        if (!atapi_send_data(m_buffer.bytes, 8))
        {
            return atapi_cmd_error(ATAPI_SENSE_ABORTED_CMD, 0);
        }

        m_devinfo.media_status_events = ATAPI_MEDIA_EVENT_NOCHG;
        return atapi_cmd_ok();
    }
    else
    {
        // No events to report
        uint8_t *buf = m_buffer.bytes;
        buf[0] = 0;
        buf[1] = 2; // EventDataLength
        buf[2] = 0x00; // Media status events
        buf[3] = 0x04; // Supported events
        atapi_send_data(m_buffer.bytes, 4);
        return atapi_cmd_ok();
    }
}

bool IDEATAPIDevice::atapi_read_capacity(const uint8_t *cmd)
{
    if (!is_medium_present()) return atapi_cmd_not_ready_error();

    uint32_t last_lba = this->capacity_lba() - 1;
    uint8_t *buf = m_buffer.bytes;
    write_be32(&buf[0], last_lba);
    write_be32(&buf[4], m_devinfo.bytes_per_sector);
    atapi_send_data(buf, 8);

    return atapi_cmd_ok();
}

// Parse ATAPI READ commands
bool IDEATAPIDevice::atapi_read(const uint8_t *cmd)
{
    uint32_t lba, transfer_len;
    if (cmd[0] == ATAPI_CMD_READ6)
    {
        lba = parse_be24(&cmd[1]) & 0x1FFFFF;
        transfer_len = cmd[4];
        if (transfer_len == 0) transfer_len = 256;
    }
    else if (cmd[0] == ATAPI_CMD_READ10)
    {
        lba = parse_be32(&cmd[2]);
        transfer_len = parse_be16(&cmd[7]);
    }
    else if (cmd[0] == ATAPI_CMD_READ12)
    {
        lba = parse_be32(&cmd[2]);
        transfer_len = parse_be32(&cmd[6]);
    }
    else
    {
        assert(false);
    }

    if (!is_medium_present()) return atapi_cmd_not_ready_error();

    if (lba + transfer_len > capacity_lba())
    {
        logmsg("-- Host attempted read at LBA ", (int64_t)lba, "+", (int64_t)transfer_len,
            ", beyond capacity ", (int64_t)capacity_lba(), ", packet ", bytearray(cmd, 12));
        return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_LBA_OUT_OF_RANGE);
    }

    dbgmsg("-- Read ", (int64_t)transfer_len, " sectors starting at ", (int64_t)lba);
    return doRead(lba, transfer_len);
}

// Start actual read transfer from image file (can be called directly by subclasses)
bool IDEATAPIDevice::doRead(uint32_t lba, uint32_t transfer_len)
{
    bool status = m_image->read((uint64_t)lba * m_devinfo.bytes_per_sector,
                                m_devinfo.bytes_per_sector, transfer_len,
                                this);

    if (status)
    {
        return atapi_send_wait_finish() && atapi_cmd_ok();
    }
    else
    {
        return atapi_cmd_error(ATAPI_SENSE_MEDIUM_ERROR, 0);
    }
}

// IDEImage implementation calls this when new data is available from file.
// This will send the data to IDE bus.
ssize_t IDEATAPIDevice::read_callback(const uint8_t *data, size_t blocksize, size_t num_blocks)
{
    platform_poll();
    ssize_t blocks_sent = atapi_send_data_async(data, blocksize, num_blocks);
    if (blocks_sent > 0)
        g_ide_activity.add_read(m_devconfig.dev_index, blocks_sent * blocksize);
    return blocks_sent;
}

// Parse ATAPI WRITE command
bool IDEATAPIDevice::atapi_write(const uint8_t *cmd)
{
    if (!m_devinfo.writable || (m_image && !m_image->writable()))
    {
        return atapi_cmd_error(ATAPI_SENSE_ABORTED_CMD, ATAPI_ASC_WRITE_PROTECTED);
    }
    else if (!is_medium_present())
    {
        return atapi_cmd_not_ready_error();
    }

    uint32_t lba, transfer_len;
    if (cmd[0] == ATAPI_CMD_WRITE6)
    {
        lba = parse_be24(&cmd[1]) & 0x1FFFFF;
        transfer_len = cmd[4];
        if (transfer_len == 0) transfer_len = 256;
    }
    else if (cmd[0] == ATAPI_CMD_WRITE10 || cmd[0] == ATAPI_CMD_WRITE_AND_VERIFY10)
    {
        lba = parse_be32(&cmd[2]);
        transfer_len = parse_be16(&cmd[7]);
    }
    else if (cmd[0] == ATAPI_CMD_WRITE12)
    {
        lba = parse_be32(&cmd[2]);
        transfer_len = parse_be32(&cmd[6]);
    }
    else
    {
        assert(false);
    }

    if (lba + transfer_len > capacity_lba())
    {
        logmsg("-- Host attempted write at LBA ", (int64_t)lba, "+", (int64_t)transfer_len,
            ", beyond capacity ", (int64_t)capacity_lba(), ", packet ", bytearray(cmd, 12));
        return atapi_cmd_error(ATAPI_SENSE_ILLEGAL_REQ, ATAPI_ASC_LBA_OUT_OF_RANGE);
    }

    // The data must be on the medium before the command completes with FUA (Force Unit
    // Access) set, and for WRITE AND VERIFY. Otherwise the write cache can be used.
    bool fua = (cmd[0] == ATAPI_CMD_WRITE10 || cmd[0] == ATAPI_CMD_WRITE12) && (cmd[1] & 0x08);
    m_atapi_state.write_can_buffer = !fua && cmd[0] != ATAPI_CMD_WRITE_AND_VERIFY10;

    dbgmsg("-- Write ", (int64_t)transfer_len, " sectors starting at ", (int64_t)lba, fua ? " FUA" : "");
    bool result = doWrite(lba, transfer_len);
    m_atapi_state.write_can_buffer = false;
    return result;
}

// Start write transfer to image file. Can be called directly by subclasses.
bool IDEATAPIDevice::doWrite(uint32_t lba, uint32_t transfer_len)
{
    // With the write cache enabled, let the last SD card write of the command complete in
    // the background while the host handles the interrupt and sends the next command.
    // A failure is reported to the host as a deferred error, or by SYNCHRONIZE CACHE.
    bool buffer_last = m_atapi_state.write_cache_enabled && m_atapi_state.write_can_buffer;
    m_image->set_buffer_last_write(buffer_last);
    bool status = m_image->write((uint64_t)lba * m_devinfo.bytes_per_sector,
                                m_devinfo.bytes_per_sector, transfer_len,
                                this);
    m_image->set_buffer_last_write(false);
    if (buffer_last)
    {
        set_write_buffer_owner(lba);
    }

    if (status)
    {
        return atapi_cmd_ok();
    }
    else if (m_atapi_state.crc_errors > 0)
    {
        logmsg("-- Detected ", m_atapi_state.crc_errors, " CRC errors during write to LBA ",
            (int64_t)lba, ", reporting error to host");
        return atapi_cmd_error(ATAPI_SENSE_HARDWARE_ERROR, ATAPI_ASC_CRC_ERROR);
    }
    else
    {
        return atapi_cmd_error(ATAPI_SENSE_MEDIUM_ERROR, 0);
    }
}

// Called by IDEImage to request reception of more data from IDE bus
ssize_t IDEATAPIDevice::write_callback(uint8_t *data, size_t blocksize, size_t num_blocks, bool first_xfer, bool last_xfer)
{
    if (atapi_recv_data(data, blocksize, num_blocks))
    {
        g_ide_activity.add_write(m_devconfig.dev_index, num_blocks * blocksize);
        return num_blocks;
    }
    else
    {
        logmsg("IDEATAPIDevice::write_callback(", (int)blocksize, ", ", (int)num_blocks, ") failed");
        return -1;
    }
}

size_t IDEATAPIDevice::atapi_get_mode_page(uint8_t page_ctrl, uint8_t page_idx, uint8_t *buffer, size_t max_bytes)
{
    return 0;
}

void IDEATAPIDevice::atapi_set_mode_page(uint8_t page_ctrl, uint8_t page_idx, const uint8_t *buffer, size_t length)
{
    if (page_idx == ATAPI_MODESENSE_CACHING && length >= 3 && m_devinfo.writable)
    {
        bool wce = (buffer[2] & 0x04) != 0;
        dbgmsg("-- MODE SELECT caching page, write cache ", wce ? "enabled" : "disabled");
        m_atapi_state.write_cache_enabled = wce && write_cache_supported();
        if (!wce)
        {
            // Empty the cache like a drive does. A failure is reported as a deferred error.
            sync_write_buffer("MODE SELECT disable write cache");
        }
    }
}

uint8_t IDEATAPIDevice::caching_mode_page_flags(uint8_t page_ctrl)
{
    // WCE (write cache enable) can be changed only when SD card writes can be buffered
    const uint8_t WCE = 0x04;
    bool supported = write_cache_supported() && m_devinfo.writable;
    if (page_ctrl == 1)
    {
        return supported ? WCE : 0;
    }

    bool enabled;
    if (page_ctrl == 0)
        enabled = m_atapi_state.write_cache_enabled; // Current
    else
        enabled = m_devconfig.write_cache; // Default and saved: the write_cache setting
    return (supported && enabled) ? WCE : 0;
}

bool IDEATAPIDevice::atapi_synchronize_cache(const uint8_t *cmd)
{
    // The last SD card write of a write command can still be in progress. Complete it, and
    // report it here if it fails. A failure found earlier was already reported as a deferred
    // error before this command ran.
    bool synced = sync_write_buffer("SYNCHRONIZE CACHE");
    bool failed = m_write_buffer_error.pending;
    if (!synced || failed)
    {
        logmsg("-- SYNCHRONIZE CACHE failed: SD card sync ", synced ? "ok" : "failed",
               failed ? ", buffered write lost" : "");
        m_write_buffer_error.pending = false;
        return atapi_cmd_error(ATAPI_SENSE_MEDIUM_ERROR, ATAPI_ASC_WRITE_ERROR_AUTO_REALLOCATION_FAILED);
    }
    return atapi_cmd_ok();
}

bool IDEATAPIDevice::atapi_deferred_error()
{
    if (ide_phy_is_command_interrupted())
    {
        // Report it on the new command instead
        return true;
    }

    uint32_t lba = m_write_buffer_error.lba;
    logmsg("-- Reporting failed buffered write of command LBA ", lba, " as a deferred error");
    m_write_buffer_error.pending = false;
    atapi_cmd_error(ATAPI_SENSE_MEDIUM_ERROR, ATAPI_ASC_WRITE_ERROR_AUTO_REALLOCATION_FAILED);
    m_atapi_state.sense_deferred = true;
    m_atapi_state.sense_info = lba;
    return true;
}

size_t IDEATAPIDevice::atapi_get_configuration(uint8_t return_type, uint16_t feature, uint8_t *buffer, size_t max_bytes)
{
    if (feature == ATAPI_FEATURE_PROFILES)
    {
        // List of profiles supported by device
        write_be16(&buffer[0], feature);
        buffer[2] = 0x03; // Version, Persistent, Current
        buffer[3] = m_devinfo.num_profiles * 4;

        for (int i = 0; i < m_devinfo.num_profiles; i++)
        {
            // Profile descriptor: profile number, CurrentP flag, reserved
            uint8_t *profile = &buffer[4 + i * 4];
            write_be16(&profile[0], m_devinfo.profiles[i]);
            profile[2] = (is_medium_present() && m_devinfo.profiles[i] == m_devinfo.current_profile) ? 1 : 0;
            profile[3] = 0;
        }

        return 4 + m_devinfo.num_profiles * 4;
    }

    if (feature == ATAPI_FEATURE_CORE)
    {
        write_be16(&buffer[0], feature);
        buffer[2] = 0x07;
        buffer[3] = 8;
        write_be32(&buffer[4], 2); // ATAPI standard
        buffer[8] = 0; // DBE not supported
        buffer[9] = 0;
        buffer[10] = 0;
        buffer[11] = 0;
        return 12;
    }

    return 0;
}

bool IDEATAPIDevice::is_medium_present()
{
    return has_image() && !(m_devinfo.removable && (m_removable.ejected || is_loaded_without_media()));
}

void IDEATAPIDevice::eject_button_poll(bool immediate)
{
    // treat '1' to '0' transitions as eject actions
    static uint8_t previous = 0x00;
    uint8_t bitmask = platform_get_buttons();
    uint8_t ejectors = (previous ^ bitmask) & previous;
    previous = bitmask;

    // defer ejection until the bus is idle
    static uint8_t deferred = 0x00;
    if (!immediate)
    {
        deferred |= ejectors;
        return;
    }
    else
    {
        ejectors |= deferred;
        deferred = 0;

        if (ejectors)
        {
            dbgmsg("Ejection button pressed");
            if (is_loaded_without_media())
            {
                set_loaded_without_media(false);
                if(m_removable.load_first_image_cb) 
                {
                    m_removable.load_first_image_cb();
                    m_removable.load_first_image_cb = nullptr;
                }
                loaded_new_media();
            }
            else if (m_removable.ejected)
            {
                insert_next_media(m_image);
            }
            else
            {
                button_eject_media();
            }
        }
        return;
    }
}

void IDEATAPIDevice::set_eject_deferred()
{
    dbgmsg("Ejection deferred, host is preventing media from being ejected");
    m_removable.deferred_image_name[0] = '\0';
    m_removable.is_load_deferred = true;
    g_StatusController.SetIsDeferred(true);
}

void IDEATAPIDevice::clear_eject_deferred()
{
    if (m_removable.is_load_deferred && m_removable.deferred_image_name[0] == '\0')
    {
        m_removable.is_load_deferred = false;
        g_StatusController.SetIsDeferred(false);
    }
}

void IDEATAPIDevice::button_eject_media()
{
 if (!m_removable.prevent_removable || m_removable.ignore_prevent_removal)
        eject_media();
    else
        set_eject_deferred();
}

void IDEATAPIDevice::eject_media()
{
    if (!m_removable.ejected)
    {
        // Complete a buffered write to the image before it goes away.
        // A failure is reported to the host as a deferred error.
        sync_write_buffer("Eject");

        if (m_image)
        {
            char filename[MAX_FILE_PATH+1];
            m_image->get_image_name(filename, sizeof(filename));
            logmsg("Device ejecting media: \"", filename, "\"");
        }
        else
        {
            logmsg("Device ejecting media");
        }
        m_removable.ejected = true;
        clear_eject_deferred();
    }
    else
        dbgmsg("---- Eject request ignored or delayed");
}

void IDEATAPIDevice::insert_media(IDEImage *image)
{
    if (!m_devinfo.removable)
        return;

    char filename[MAX_FILE_PATH + 1];

    // Use the already-open image directly if one was provided.
    if (image && image->get_image_name(filename, sizeof(filename)))
    {
        set_image(image);
        loaded_new_media();
        return;
    }

    // No open image provided; use the iterator to find and open one.
    zuluide::images::ImageIterator img_iterator;
    // Only images that this device type can use, see Image::IsCompatibleWithDriveType()
    img_iterator.SetDriveTypeFilter(g_ide_imagefile.get_drive_type());
    img_iterator.Reset();
    if (!img_iterator.IsEmpty())
    {
        img_iterator.MoveNext();
        g_ide_imagefile.clear();
        if (g_ide_imagefile.open_file(img_iterator.Get().GetFilename().c_str()))
        {
            set_image(&g_ide_imagefile);
            loaded_new_media();
        }
    }
    img_iterator.Cleanup();
}

bool IDEATAPIDevice::insert_next_media(IDEImage *image)
{
    bool loaded_media = false;
    zuluide::images::ImageIterator img_iterator;
    // Only images that this device type can use, see Image::IsCompatibleWithDriveType()
    img_iterator.SetDriveTypeFilter(g_ide_imagefile.get_drive_type());
    if (m_devinfo.removable && m_removable.ejected)
    {
        img_iterator.Reset();
        if (!img_iterator.IsEmpty())
        {
            if (image && image->get_image_name(m_filename, sizeof(m_filename)))
            {
                if (!img_iterator.MoveToFile(m_filename))
                {
                    img_iterator.MoveNext();
                }
            }
            else
            {
                img_iterator.MoveNext();
            }

            if (img_iterator.IsLast())
            {
                img_iterator.MoveFirst();
            }
            else
            {
                img_iterator.MoveNext();
            }

            g_ide_imagefile.clear();
            if (g_ide_imagefile.open_file(img_iterator.Get().GetFilename().c_str(), !m_devinfo.writable))
            {
                // Set the image on the device before notifying ZuluControl.
                // status_observer() will detect the file is already open and skip
                // its own load_image() call, preventing a duplicate open and
                // a duplicate loaded_new_media().
                set_image(&g_ide_imagefile);
                g_StatusController.LoadImage(img_iterator.Get());
                g_previous_controller_status = g_StatusController.GetStatus();
                loaded_new_media();
                loaded_media = true;
            }
        }
        img_iterator.Cleanup();
    }
    return loaded_media;
}

void IDEATAPIDevice::sd_card_inserted()
{
    if (m_devinfo.removable
        && m_removable.reinsert_media_after_sd_insert
        && m_removable.ejected)
    {

        if (m_image && m_image->get_image_name(m_filename, sizeof(m_filename)) && m_filename[0] != '\0')
        {
            loaded_new_media();
        }
        else
        {
            insert_next_media(m_image);
        }
    }
}

void IDEATAPIDevice::set_inquiry_strings(const char* default_vendor, const char* default_product, const char* default_version)
{
    char input_str[17];
    uint8_t input_len;

    memset(input_str, '\0', 17);
    input_len = ini_gets("IDE", "atapi_product", default_product, input_str, 17, CONFIGFILE);
    if (input_len > 16) input_len = 16;
    memcpy(m_devinfo.atapi_product, input_str, input_len);
    formatDriveInfoField(m_devinfo.atapi_product, 16, false);

    memset(input_str, '\0', 9);
    input_len = ini_gets("IDE","atapi_vendor", default_vendor, input_str, 9, CONFIGFILE);
    if (input_len > 8) input_len = 8;
    memcpy(m_devinfo.atapi_vendor, input_str, input_len);
    formatDriveInfoField(m_devinfo.atapi_vendor, 8, false);

    memset(input_str, '\0', 5);
    input_len = ini_gets("IDE","atapi_version", default_version, input_str, 5, CONFIGFILE);
    if (input_len > 16) input_len = 4;
    memcpy(m_devinfo.atapi_version, input_str, input_len);
    formatDriveInfoField(m_devinfo.atapi_version, 4, false);
}

void IDEATAPIDevice::set_not_ready(bool not_ready)
{
    if (ini_getbool("IDE", "set_not_ready_on_insert", 0, CONFIGFILE))
        m_atapi_state.not_ready = not_ready;
}
