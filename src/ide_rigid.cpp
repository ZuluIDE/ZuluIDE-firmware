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

#include "ide_rigid.h"
#include "ide_utils.h"
#include "atapi_constants.h"
#include "ide_security_log.h"
#include "ZuluIDE.h"

// Forward declaration for load_image function defined in ZuluIDE.cpp
namespace zuluide { namespace images { class Image; } }
void load_image(const zuluide::images::Image& toLoad, bool insert = true);
// Forward declaration — defined in ZuluIDE.cpp
extern void save_logfile(bool always);
#include "ZuluIDE_config.h"
#include <minIni.h>
#include "ide_activity.h"
extern uint8_t g_ide_signals;
static uint8_t ide_disk_buffer[512];

static bool find_chs_capacity(uint64_t lba, uint16_t max_cylinders, uint8_t min_heads, uint16_t &c, uint8_t &h, uint8_t &s)
{
    bool found_chs = false;
    uint32_t cylinders;
    for (uint8_t heads = 16 ; heads >= min_heads; heads--)
    {
        if (lba % heads != 0)
            continue;
        for (uint8_t sectors = 63; sectors >= 1; sectors--)
        {
            if (lba % (heads * sectors) == 0)
            {
                cylinders = lba / (heads * sectors);
                if (cylinders > max_cylinders)
                    continue;
                found_chs = true;
                c = (uint16_t) cylinders;
                h = heads;
                s = sectors;
                break;
            }
        }
        if (found_chs)
            break;
    }
    return found_chs;
}

void IDERigidDevice::initialize(int devidx)
{

    IDEDevice::initialize(devidx);

    memset(&m_devinfo, 0, sizeof(m_devinfo));
    memset(&m_ata_state, 0, sizeof(m_ata_state));
    // No DMA mode at power on, as after hardware reset, until the host selects one with SET FEATURES
    // or the force_dma_mode setting enables one
    m_ata_state.udma_mode = -1;
    m_ata_state.mwdma_mode = -1;
    m_ata_state.swdma_mode = -1;
    apply_force_dma_mode(m_ata_state.udma_mode, m_ata_state.mwdma_mode, m_ata_state.swdma_mode);
    m_ata_state.write_cache_enabled = write_cache_supported() && m_devconfig.write_cache;
    memset(&m_removable, 0, sizeof(m_removable));
    m_devinfo.bytes_per_sector = 512;
    m_devinfo.seek_delay_ms = ini_getl("IDE", "seek_delay", 1, CONFIGFILE);
}

void IDERigidDevice::print_device_config()
{
    char imgfile[MAX_FILE_PATH + 1];
    if (!m_image || !m_image->get_image_name(imgfile, sizeof(imgfile))) strcpy(imgfile, "not loaded");
    logmsg("-- ATA hard drive, image ", imgfile);
    IDEDevice::print_device_config();
    logmsg("-- Max set multiple: ", (int) m_devconfig.max_set_multiple, " (phy max ", (int)m_phy_caps.max_set_multiple, ")");
}

void IDERigidDevice::post_image_setup()
{
    IDEDevice::post_image_setup();

    uint64_t cap = capacity();
    uint64_t lba = capacity_lba();

    bool found_chs = false;
    const char *method = "";

    if (m_devconfig.ide_sectors &&
        m_devconfig.ide_heads &&
        m_devconfig.ide_cylinders)
    {
        m_devinfo.cylinders = m_devconfig.ide_cylinders;
        m_devinfo.heads = m_devconfig.ide_heads;
        m_devinfo.sectors_per_track = m_devconfig.ide_sectors;
        found_chs = true;
        method = "INI config";
    }
    else if (m_image->direct_file() && m_image->direct_file()->setCHS(m_devinfo.cylinders, m_devinfo.heads, m_devinfo.sectors_per_track))
    {
        // Use settings from container, for example Microsoft VHD
        method = "container config";
    }
    else if (cap <= IDE_CHS_528MB_LIMIT_BYTES)
    {
        found_chs = find_chs_capacity(lba, 1024, 1, m_devinfo.cylinders, m_devinfo.heads, m_devinfo.sectors_per_track);
        if (!found_chs)
        {
            m_devinfo.heads = 16;
            m_devinfo.sectors_per_track = 63;
            m_devinfo.cylinders = lba / (m_devinfo.heads * m_devinfo.sectors_per_track);
        }
        method = "image";
    }
    else if (cap <= IDE_CHS_8GB_WITH_GAP_LIMIT_BYTES)
    {
        found_chs = find_chs_capacity(lba, 16383, 9, m_devinfo.cylinders, m_devinfo.heads, m_devinfo.sectors_per_track);
        if (!found_chs)
            found_chs = find_chs_capacity(lba, 32767, 5, m_devinfo.cylinders, m_devinfo.heads, m_devinfo.sectors_per_track);
        if (!found_chs)
            found_chs = find_chs_capacity(lba, 65535, 1, m_devinfo.cylinders, m_devinfo.heads, m_devinfo.sectors_per_track);
        if (!found_chs)
        {
            m_devinfo.heads = 16;
            m_devinfo.sectors_per_track = 63;
            m_devinfo.cylinders = lba / (m_devinfo.heads * m_devinfo.sectors_per_track);

        }
        method = "image";
    }

    else
    {
        m_devinfo.cylinders = 16383;
        m_devinfo.heads = 16;
        m_devinfo.sectors_per_track = 63;
        method = "defaults for large image";
    }
    m_devinfo.current_cylinders = m_devinfo.cylinders;
    m_devinfo.current_heads = m_devinfo.heads;
    m_devinfo.current_sectors = m_devinfo.sectors_per_track;
    logmsg("-- Selected Cylinders/Heads/Sectors settings from ", method, " with size ", (int) (capacity() / 1000000), "MB (total sectors = ", (int64_t)lba,") as C: ", (int) m_devinfo.cylinders,
        " H: ",(int) m_devinfo.heads,
        " S: ", (int) m_devinfo.sectors_per_track);
    if (!found_chs)
    {
        uint32_t difference = lba - (m_devinfo.cylinders * m_devinfo.heads * m_devinfo.sectors_per_track);
        logmsg("-- Reported CHS has ", (int64_t) difference, " fewer blocks than the image's LBA capacity which does not exactly fit in any CHS combination");
    }
    m_devinfo.writable = true;

    set_ident_strings("ZuluIDE Hard Drive", "123456789", "1.0");
}

void IDERigidDevice::reset()
{
    m_devinfo.current_cylinders = m_devinfo.cylinders;
    m_devinfo.current_heads = m_devinfo.heads;
    m_devinfo.current_sectors = m_devinfo.sectors_per_track;
    memset(&m_removable, 0, sizeof(m_removable));
}

void IDERigidDevice::set_image(IDEImage *image)
{
    if (m_image && !image && !is_removable())
    {
        logmsg("-- WARNING: Unloading media for non-removable hard drive, expect host to report error");
    }

    m_image = image;
}

void IDERigidDevice::insert_media(IDEImage *image)
{
    m_image = image;
}


bool IDERigidDevice::handle_command(ide_registers_t *regs)
{
    // A buffered SD card write may have failed in the background since the last command
    check_write_buffer_failures();

    delay(m_devconfig.access_delay);

    if (m_devinfo.seek_executed)
    {
        regs->status = IDE_STATUS_BSY;
        ide_phy_set_regs(regs);
        uint32_t elapsed = millis() - m_devinfo.seek_start_time_ms;
        if (elapsed < m_devinfo.seek_delay_ms)
        {
            delay(m_devinfo.seek_delay_ms - elapsed);
        }
        dbgmsg("-- Seek delay completed, continuing command");
        m_devinfo.seek_executed = false;
    }

    switch (regs->command)
    {
        // Device reset command is only for ATAPI devices, make
        // sure we appear like non-ATAPI device.
        case IDE_CMD_DEVICE_RESET:
        case IDE_CMD_IDENTIFY_PACKET_DEVICE:
            return set_device_signature(regs, IDE_ERROR_ABORT, false);

        // PACKET command is only for ATAPI devices. Some hosts send it to every device
        // when looking for a CD-ROM to boot from, e.g. the IBM PC 330 BIOS sends TEST UNIT
        // READY to each device and retries it 10 times before trying the next device.
        // Abort it as a non-packet device should.
        case IDE_CMD_PACKET: return cmd_packet_abort(regs);

        // Supported IDE commands
        case IDE_CMD_NOP: return cmd_nop(regs);
        case IDE_CMD_SET_FEATURES: return cmd_set_features(regs);
        case IDE_CMD_SET_MULTIPLE_MODE: return cmd_set_multiple_mode(regs);
        case IDE_CMD_SEEK: return cmd_seek(regs);
        case IDE_CMD_READ_DMA_WOUT_RETRY: [[fallthrough]];
        case IDE_CMD_READ_DMA: return cmd_read(regs, true, false, false);
        case IDE_CMD_WRITE_DMA_WOUT_RETRY: [[fallthrough]];
        case IDE_CMD_WRITE_DMA: return cmd_write(regs, true, false);
        case IDE_CMD_READ_SECTORS_WOUT_RETRY: [[fallthrough]];
        case IDE_CMD_READ_SECTORS: return cmd_read(regs, false, false, false);
        case IDE_CMD_READ_MULTIPLE: return cmd_read(regs, false, false, true);
        case IDE_CMD_READ_VERIFY_SECTORS_WOUT_RETRY: [[fallthrough]];
        case IDE_CMD_READ_VERIFY_SECTORS: return cmd_read(regs, false, true, false);
        case IDE_CMD_WRITE_SECTORS_WOUT_RETRY: [[fallthrough]];
        case IDE_CMD_WRITE_SECTORS: return cmd_write(regs, false, false);
        case IDE_CMD_WRITE_MULTIPLE: return cmd_write(regs, false, true);
        case IDE_CMD_READ_SECTORS_EXT: return cmd_read(regs, false, false, false);
        case IDE_CMD_READ_DMA_EXT: [[fallthrough]];
        case IDE_CMD_READ_MULTIPLE_EXT: [[fallthrough]];
        case IDE_CMD_READ_VERIFY_SECTORS_EXT:
            return cmd_read(regs,
                            regs->command == IDE_CMD_READ_DMA_EXT,
                            regs->command == IDE_CMD_READ_VERIFY_SECTORS_EXT,
                            regs->command == IDE_CMD_READ_MULTIPLE_EXT);
        case IDE_CMD_WRITE_SECTORS_EXT: return cmd_write(regs, false, false);
        case IDE_CMD_WRITE_DMA_EXT: [[fallthrough]];
        case IDE_CMD_WRITE_MULTIPLE_EXT:
            return cmd_write(regs,
                             regs->command == IDE_CMD_WRITE_DMA_EXT,
                             regs->command == IDE_CMD_WRITE_MULTIPLE_EXT);
        case IDE_CMD_FLUSH_CACHE_EXT:
            return cmd_flush_cache(regs);
        case IDE_CMD_FLUSH_CACHE: return cmd_flush_cache(regs);
        case IDE_CMD_READ_BUFFER: return cmd_read_buffer(regs);
        case IDE_CMD_WRITE_BUFFER: return cmd_write_buffer(regs);
        case IDE_CMD_INIT_DEV_PARAMS: return cmd_init_dev_params(regs);
        case IDE_CMD_IDENTIFY_DEVICE: return cmd_identify_device(regs);
        case IDE_CMD_RECALIBRATE: return cmd_recalibrate(regs);
        case IDE_CMD_STANDBY_IMMEDIATE_94H: [[fallthrough]];
        case IDE_CMD_STANDBY_IMMEDIATE_E0H: [[fallthrough]];
        case IDE_CMD_STANDBY_96H:           [[fallthrough]];
        case IDE_CMD_STANDBY_E2H: return cmd_standby(regs);
        case IDE_CMD_IDLE_IMMEDIATE_95H: [[fallthrough]];
        case IDE_CMD_IDLE_IMMEDIATE_E1H: [[fallthrough]];
        case IDE_CMD_IDLE_97H:           [[fallthrough]];
        case IDE_CMD_IDLE_E3H: return cmd_idle(regs);
        case IDE_CMD_CHECK_POWER_MODE: return cmd_check_power_mode(regs);
        case IDE_CMD_GET_MEDIA_STATUS: return cmd_get_media_status(regs);
        // ATA Security commands — accept silently to placate hosts that probe or
        // attempt unlock/password sequences during startup.  No state is kept:
        // passwords are ignored, lock/unlock is a no-op, every command succeeds
        // with no error so the host continues to the data phase.  Each event is
        // logged to zululog.txt and flushed to the SD card immediately so the
        // trace survives a host-driven reset right after the unlock.
        case IDE_CMD_SECURITY_SET_PASSWORD:     [[fallthrough]];
        case IDE_CMD_SECURITY_UNLOCK:           [[fallthrough]];
        case IDE_CMD_SECURITY_ERASE_PREPARE:    [[fallthrough]];
        case IDE_CMD_SECURITY_FREEZE_LOCK:      [[fallthrough]];
        case IDE_CMD_SECURITY_DISABLE_PASSWORD: return log_security_event(regs);
        case IDE_CMD_SLEEP_99H: [[fallthrough]];
        case IDE_CMD_SLEEP_E6H: return cmd_stubbed(regs);

        default: return false;
    }
}

static bool is_lba_mode(ide_registers_t *regs)
{
    return regs->device & IDE_DEVICE_LBA;
}

bool IDERigidDevice::cmd_nop(ide_registers_t *regs)
{
    // CMD_NOP always fails with CMD_ABORTED
    regs->error = IDE_ERROR_ABORT;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
    return true;
}

bool IDERigidDevice::cmd_packet_abort(ide_registers_t *regs)
{
    dbgmsg("-- Not a packet device, aborting PACKET command");
    regs->error = IDE_ERROR_ABORT;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
    return true;
}

// Set configuration based on register contents
bool IDERigidDevice::cmd_set_features(ide_registers_t *regs)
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
            dbgmsg("-- DEV", m_devconfig.dev_index, ": Set PIO default transfer mode");
            m_ata_state.pio_mode = 0;
            ide_phy_set_pio_mode(0);
        }
        else if (mode_major == 1 && mode_minor <= m_devconfig.max_pio_mode)
        {
            dbgmsg("-- DEV", m_devconfig.dev_index, ": Set PIO transfer mode ", (int)mode_minor);
            m_ata_state.pio_mode = mode_minor;
            ide_phy_set_pio_mode(mode_minor);
        }
        else if (mode_major == 2 && mode_minor <= m_devconfig.max_swdma_mode)
        {
            // Only one DMA mode is enabled at a time
            m_ata_state.swdma_mode = mode_minor;
            m_ata_state.mwdma_mode = -1;
            m_ata_state.udma_mode = -1;
            dbgmsg("-- DEV", m_devconfig.dev_index, ": Set Single word DMA transfer mode ", (int)mode_minor);
        }
        else if (mode_major == 4 && mode_minor <= m_devconfig.max_mwdma_mode)
        {
            m_ata_state.mwdma_mode = mode_minor;
            m_ata_state.swdma_mode = -1;
            m_ata_state.udma_mode = -1;
            dbgmsg("-- DEV", m_devconfig.dev_index, ": Set Multiword DMA transfer mode ", (int)mode_minor);
        }
        else if (mode_major == 8 && mode_minor <= m_devconfig.max_udma_mode)
        {
            m_ata_state.udma_mode = mode_minor;
            m_ata_state.mwdma_mode = -1;
            m_ata_state.swdma_mode = -1;
            dbgmsg("-- DEV", m_devconfig.dev_index, ": Set UDMA transfer mode ", (int)mode_minor);
        }
        else
        {
            dbgmsg("-- DEV", m_devconfig.dev_index, ": Unsupported mode ", mode, " (major ", (int)mode_major, " minor ", (int)mode_minor, ")");
            regs->error = IDE_ERROR_ABORT;
        }
    }
    else if (feature == IDE_SET_FEATURE_DISABLE_REVERT_TO_POWERON)
    {
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Disable revert to power-on defaults");
        m_ata_state.revert_to_poweron = false;
    }
    else if (feature == IDE_SET_FEATURE_ENABLE_REVERT_TO_POWERON)
    {
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Enable revert to power-on defaults");
        m_ata_state.revert_to_poweron = true;
    }
    else if (feature == IDE_SET_FEATURE_ENABLE_ECC)
    {
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Enable ECC --");
    }
    else if (feature == IDE_SET_FEATURE_VENDOR_ECC)
    {
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Vendor length of ECC stubbed out");
    }
    else if (feature == IDE_SET_FEATURE_ENABLE_READ_AHEAD)
    {
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Enable read look-ahead --");
    }
    else if (feature == IDE_SET_FEATURE_ENABLE_WRITE_CACHE)
    {
        // Without SD card write buffering this is accepted but has no effect, as before
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Enable write cache");
        m_ata_state.write_cache_enabled = write_cache_supported();
    }
    else if (feature == IDE_SET_FEATURE_DISABLE_WRITE_CACHE)
    {
        // Write commands complete only after the data is on the SD card, see cmd_write()
        dbgmsg("-- DEV", m_devconfig.dev_index, ": Disable write cache");
        m_ata_state.write_cache_enabled = false;
        // Empty the cache like a drive does. A failure stays pending for FLUSH CACHE.
        sync_write_buffer("SET FEATURES disable write cache");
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
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
    }

    return true;
}

bool IDERigidDevice::cmd_seek(ide_registers_t *regs)
{
    // always return expected value
    if (m_devinfo.seek_delay_ms == 0)
    {
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
        return true;
    }
    ide_phy_assert_irq(IDE_STATUS_BSY);
    m_devinfo.seek_start_time_ms = millis();
    m_devinfo.seek_executed = true;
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

bool IDERigidDevice::cmd_read(ide_registers_t *regs, bool dma_transfer, bool verify_only, bool is_multiple)
{
    if (dma_transfer && m_ata_state.udma_mode < 0 && m_ata_state.mwdma_mode < 0 && m_ata_state.swdma_mode < 0)
    {
        dbgmsg("READ DMA when DMA mode is not set");
        return false;
    }

    if (is_multiple && m_ata_state.multiple_mode_sectors == 0)
    {
        dbgmsg("READ MULTIPLE when multiple mode is not set");
        return false;
    }

    if (is_multiple && m_ata_state.multiple_mode_sectors > m_devconfig.max_set_multiple)
        return false;

    uint32_t lba = 0;
    uint16_t sector_count = regs->sector_count == 0 ? 256 : regs->sector_count;
    uint8_t head = 0;
    uint16_t cylinder = 0;
    uint8_t sector = 0;
    m_ata_state.data_state = ATA_DATA_IDLE;
    m_ata_state.dma_requested = dma_transfer;
    m_ata_state.crc_errors = 0;

    if (is_lba_mode(regs))
    {
        lba |= (regs->device & 0xF) << 24;
        lba |= regs->lba_high << 16;
        lba |= regs->lba_mid << 8;
        lba |= regs->lba_low;
    }
    else
    {
        head = 0xF & (regs->device);
        cylinder = regs->lba_high << 8;
        cylinder |= regs->lba_mid;
        sector = regs->lba_low;
        lba = (cylinder * m_devinfo.heads + head) * m_devinfo.sectors_per_track + (sector - 1);
    }
    
    // Log MBR reads (LBA 0) for debugging
    if (lba == 0)
    {
        dbgmsg("=== MBR READ REQUEST: LBA=0, sector_count=", (int)sector_count, " ===");
        m_current_read_lba = 0;
    }
    else
    {
        m_current_read_lba = lba;
    }
    
    // access out of bounds
    if (lba >= capacity_lba())
    {
        logmsg("Read access out of bounds, lba = ", (int64_t)lba, ", capacity ", (int64_t)capacity_lba());
        lba = capacity_lba();
        regs->device = ((lba >> 24) & 0xF) | (regs->device & ~0xF);
        regs->lba_high = lba << 16;
        regs->lba_mid = lba << 8;
        regs->lba_low = lba;
        regs->error = IDE_ERROR_ABORT;
        ide_phy_set_regs(regs);
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
    }
    else if (verify_only)
    {
        // Report verify OK as long as the location is within range.
        regs->error = 0;
        regs->sector_count = 0;
        ide_phy_set_regs(regs);
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
        return true;
    }
    else
    {
        uint32_t sector_size = m_devinfo.bytes_per_sector;
        bool status = true;
        uint64_t file_offset = (uint64_t)lba * sector_size;

        dbgmsg("cmd_read: LBA=", (int64_t)lba, " sector_size=", (int)sector_size,
               " file_offset=", (int64_t)file_offset, " sector_count=", (int)sector_count);

        // Each DRQ block is sectors_per_block sectors, except for READ MULTIPLE the last
        // block has the remaining sectors if sector count is not a multiple of it.
        uint32_t sectors_per_block = is_multiple ? m_ata_state.multiple_mode_sectors : 1;
        uint32_t full_blocks = sector_count / sectors_per_block;
        uint32_t rest_sectors = sector_count % sectors_per_block;
        uint64_t rest_offset = file_offset + (uint64_t)full_blocks * sectors_per_block * sector_size;

        // For PIO transfers, the PHY decrements the sector count register after each
        // DRQ block and only sets BSY between blocks, not after the last one.
        bool track_sectors = !dma_transfer && sector_size * sectors_per_block <= m_devconfig.max_blocksize;

        if (full_blocks > 0)
        {
            // Track all sectors of the command, so that the PHY keeps BSY after the
            // last full block if a partial block still follows.
            m_ata_state.datain_track_sectors = track_sectors ? sector_count : 0;
            status = m_image->read(file_offset, sector_size * sectors_per_block, full_blocks, this);
        }

        if (status && rest_sectors > 0)
        {
            // Block size changes, so the PHY transfer is restarted for the last block
            m_ata_state.datain_track_sectors = track_sectors ? rest_sectors : 0;
            status = m_image->read(rest_offset, sector_size * rest_sectors, 1, this);
        }

        m_ata_state.datain_track_sectors = 0;

        if (status)
        {
            status = ata_send_wait_finish();
        }

        m_ata_state.data_state = ATA_DATA_IDLE;
        if (status)
        {
            if (dma_transfer)
            {
                // DMA transfer completion is indicated by interrupt
                ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
            }
            else if (!ide_phy_is_ata_write_complete())
            {
                // For PIO DATA IN transfer there is no interrupt after the last block.
                // If the PHY tracked the sectors, it has already set this status after the
                // last sector and host may be writing the next command's registers already.
                regs->sector_count = 0;
                regs->status = IDE_STATUS_DEVRDY | IDE_STATUS_DSC;
                ide_phy_set_regs(regs);
            }
        }
        else
        {
            regs->error = IDE_ERROR_ABORT;
            ide_phy_set_regs(regs);
            ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
        }
    }
    return true;
}

bool IDERigidDevice::cmd_write(ide_registers_t *regs, bool dma_transfer, bool is_multiple)
{
    if (dma_transfer && m_ata_state.udma_mode < 0 && m_ata_state.mwdma_mode < 0 && m_ata_state.swdma_mode < 0)
    {
        dbgmsg("WRITE DMA when DMA mode is not set");
        return false;
    }

    if (is_multiple && m_ata_state.multiple_mode_sectors == 0)
    {
        dbgmsg("WRITE MULTIPLE when multiple mode is not set");
        return false;
    }

    if (is_multiple && m_ata_state.multiple_mode_sectors > m_devconfig.max_set_multiple)
        return false;

    uint32_t lba = 0;
    uint16_t sector_count = regs->sector_count == 0 ? 256 : regs->sector_count;
    uint8_t head = 0;
    uint16_t cylinder = 0;
    uint8_t sector = 0;
    bool status = true;
    m_ata_state.data_state = ATA_DATA_IDLE;
    m_ata_state.dma_requested = dma_transfer;
    m_ata_state.crc_errors = 0;

    if (is_lba_mode(regs))
    {
        lba |= (regs->device & 0xF) << 24;
        lba |= regs->lba_high << 16;
        lba |= regs->lba_mid << 8;
        lba |= regs->lba_low;
    }
    else
    {
        head = 0xF & (regs->device);
        cylinder = regs->lba_high << 8;
        cylinder |= regs->lba_mid;
        sector = regs->lba_low;
        lba = (cylinder * m_devinfo.heads + head) * m_devinfo.sectors_per_track + (sector - 1);
    }

    if (m_image && m_image->writable())
    {
        uint32_t sector_size = m_devinfo.bytes_per_sector;
        uint64_t file_offset = (uint64_t)lba * sector_size;

        // Each DRQ block is sectors_per_block sectors, except for WRITE MULTIPLE the last
        // block has the remaining sectors if sector count is not a multiple of it.
        uint32_t sectors_per_block = is_multiple ? m_ata_state.multiple_mode_sectors : 1;
        uint32_t full_blocks = sector_count / sectors_per_block;
        uint32_t rest_sectors = sector_count % sectors_per_block;
        uint64_t rest_offset = file_offset + (uint64_t)full_blocks * sectors_per_block * sector_size;

        // With the write cache enabled, let the last SD card write of the command complete
        // in the background while the host handles the interrupt and sends the next command.
        // A failure is reported to the host by the next FLUSH CACHE.
        bool buffer_last = m_ata_state.write_cache_enabled;

        if (full_blocks > 0)
        {
            m_image->set_buffer_last_write(buffer_last && rest_sectors == 0);
            status = m_image->write(file_offset, sector_size * sectors_per_block, full_blocks, this);
        }

        if (status && rest_sectors > 0)
        {
            m_image->set_buffer_last_write(buffer_last);
            status = m_image->write(rest_offset, sector_size * rest_sectors, 1, this);
        }
        m_image->set_buffer_last_write(false);

        if (buffer_last)
        {
            set_write_buffer_owner(lba);
        }
    }
    else
    {
        dbgmsg("IDERigidDevice::cmd_write: image is not writable");
        status = false;
    }

    if (status)
    {
        // Both DMA and PIO DATA OUT assert IRQ when the write command completes
        regs->error = 0;
        regs->sector_count = 0;
        ide_phy_set_regs(regs);
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    }
    else
    {
        regs->error = IDE_ERROR_ABORT;
        ide_phy_set_regs(regs);
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
    }
    return status;
}

bool IDERigidDevice::cmd_flush_cache(ide_registers_t *regs)
{
    // The last SD card write of a write command can still be in progress. Complete it,
    // and report an error if it or an earlier buffered write of this device failed.
    bool synced = sync_write_buffer("FLUSH CACHE");
    if (!synced || m_write_buffer_error.pending)
    {
        regs->error = IDE_ERROR_ABORT;
        if (m_write_buffer_error.pending)
        {
            // Error outputs have the address of the first sector that could not be written.
            // The failed SD card sectors are not known here, use the start LBA of the command.
            uint32_t lba = m_write_buffer_error.lba;
            logmsg("FLUSH CACHE: DEV", m_devconfig.dev_index, " reporting failed write of command LBA ", lba);
            m_write_buffer_error.pending = false;
            regs->lba_low = lba & 0xFF;
            regs->lba_mid = (lba >> 8) & 0xFF;
            regs->lba_high = (lba >> 16) & 0xFF;
            regs->device = (regs->device & 0xF0) | ((lba >> 24) & 0x0F);
        }
        ide_phy_set_regs(regs);
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
        return true;
    }

    regs->error = 0;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDERigidDevice::cmd_read_buffer(ide_registers_t *regs)
{
    m_ata_state.data_state = ATA_DATA_IDLE;
    m_ata_state.dma_requested = false;
    m_ata_state.crc_errors = 0;
    ata_send_data_block(ide_disk_buffer, 512);
    if (!ata_send_wait_finish())
    {
        logmsg("IDERigidDevice::cmd_read_buffer() failed");
        return false;
    }
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDERigidDevice::cmd_write_buffer(ide_registers_t *regs)
{

    m_ata_state.data_state = ATA_DATA_IDLE;
    m_ata_state.dma_requested = false;
    m_ata_state.crc_errors = 0;

    ide_phy_start_read_buffer(512);
    uint32_t start = millis();

    while (!ide_phy_can_read_block())
    {
        if ((uint32_t)(millis() - start) > 10000)
        {
            logmsg("IDERigidDevice::cmd_write_buffer() read timeout");
            ide_phy_stop_transfers();
            return false;
        }

        if (ide_phy_is_command_interrupted())
        {
            dbgmsg("IDERigidDevice::cmd_write_buffer() interrupted");
            return false;
        }
    }
    ide_phy_read_block(ide_disk_buffer, 512, false);
    ide_phy_stop_transfers();
    regs->status |= IDE_STATUS_BSY;
    ide_phy_set_regs(regs);

    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDERigidDevice::cmd_init_dev_params(ide_registers_t *regs)
{
    m_devinfo.current_sectors =  regs->sector_count;
    m_devinfo.current_heads = (0x0F & regs->device) + 1;
    uint64_t cap = capacity_lba();
    if (cap > 16514064)
        cap = 16514064;
    uint32_t cylinders = cap / (m_devinfo.sectors_per_track * m_devinfo.heads);
    if (cylinders > 65535)
        cylinders = 65535;
    m_devinfo.current_cylinders = cylinders;

    dbgmsg("Setting initial dev parameters: sectors/track = ", (int) m_devinfo.sectors_per_track, ", heads = ", (int)m_devinfo.heads);

    regs->status = IDE_STATUS_DEVRDY | IDE_STATUS_DSC;
    regs->error = 0;
    ide_phy_set_regs(regs);
    // Command complete
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

// Responds with 512 bytes of identification data
bool IDERigidDevice::cmd_identify_device(ide_registers_t *regs)
{
    uint16_t idf[256] = {0};

    // Apple IDE hard drive settings - model DSAA-3360
    // idf[IDE_IDENTIFY_OFFSET_GENERAL_CONFIGURATION] = 0x045A;
    // idf[IDE_IDENTIFY_OFFSET_NUM_CYLINDERS] = 0x03A1;
    // idf[IDE_IDENTIFY_OFFSET_NUM_HEADS] = 0x0010;
    // idf[IDE_IDENTIFY_OFFSET_BYTES_PER_TRACK] = 0xE808;
    // idf[IDE_IDENTIFY_OFFSET_BYTES_PER_SECTOR] = 0x0226;
    // idf[IDE_IDENTIFY_OFFSET_SECTORS_PER_TRACK] = 0x0030;
    // copy_id_string(&idf[IDE_IDENTIFY_OFFSET_SERIAL_NUMBER], 10, "PA9P8097455");
    // idf[IDE_IDENTIFY_OFFSET_BUFFER_TYPE] = 0x0003;
    // idf[IDE_IDENTIFY_OFFSET_BUFFER_SIZE_512] = 0x00C0;
    // idf[IDE_IDENTIFY_OFFSET_ECC_LONG_CMDS] = 0x0010;
    // copy_id_string(&idf[IDE_IDENTIFY_OFFSET_FIRMWARE_REV], 4, "3D1A6QA4");
    // copy_id_string(&idf[IDE_IDENTIFY_OFFSET_MODEL_NUMBER], 20, "DSAA-3360");
    // idf[IDE_IDENTIFY_OFFSET_MAX_SECTORS] = 0x0020;
    // idf[IDE_IDENTIFY_OFFSET_CAPABILITIES_1] = 0x0F00;
    // idf[IDE_IDENTIFY_OFFSET_PIO_MODE_ATA1] = 0x0200;
    // idf[IDE_IDENTIFY_OFFSET_OLD_DMA_TIMING_MODE] = 0x0200;
    // idf[IDE_IDENTIFY_OFFSET_MODE_INFO_VALID] = 0x0003;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_CYLINDERS] = 0x03A1;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_HEADS] = 0x0010;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_SECTORS_PER_TRACK] = 0x0030;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_CAPACITY_IN_SECTORS_LOW] = 0xE300;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_CAPACITY_IN_SECTORS_HI] = 0x000A;
    // idf[IDE_IDENTIFY_OFFSET_MULTI_SECTOR_VALID] = 0x0120;
    // idf[IDE_IDENTIFY_OFFSET_TOTAL_SECTORS]     = 0xE300;
    // idf[IDE_IDENTIFY_OFFSET_TOTAL_SECTORS + 1] = 0x000A;
    // idf[62] = 0;// 0x0007; // disabling single word dma
    // idf[IDE_IDENTIFY_OFFSET_MODEINFO_MULTIWORD] = 0; // 0x0103; // disabling multi-word dma
    // idf[IDE_IDENTIFY_OFFSET_MODEINFO_PIO] = 0x0001;
    // idf[IDE_IDENTIFY_OFFSET_MULTIWORD_CYCLETIME_MIN] = 0x00F0;
    // idf[IDE_IDENTIFY_OFFSET_MULTIWORD_CYCLETIME_REC] = 0x00F0;
    // idf[IDE_IDENTIFY_OFFSET_PIO_CYCLETIME_MIN] = 0x00F0;
    // idf[IDE_IDENTIFY_OFFSET_PIO_CYCLETIME_IORDY] = 0x00B4;
    // idf[129] = 0x000B;

    // Generic IDE hard drive
    uint64_t lba = capacity_lba();

    // Word 0 General Configuration - mostly depreciated in later versions of ATA-2, but some old ATA-1 hosts/drivers may expect specific values
    // Default will be 0x42 = fixed disk (0x40) | security feature set supported (bit 1)
    idf[IDE_IDENTIFY_OFFSET_GENERAL_CONFIGURATION] = (m_devconfig.ide_identify_gencfg ? m_devconfig.ide_identify_gencfg : (m_devinfo.removable ? 0x80 : 0x42)); // Device type

    idf[IDE_IDENTIFY_OFFSET_NUM_CYLINDERS] = m_devinfo.cylinders;
    idf[IDE_IDENTIFY_OFFSET_NUM_HEADS] = m_devinfo.heads;
    idf[IDE_IDENTIFY_OFFSET_BYTES_PER_TRACK] = m_devinfo.bytes_per_sector * m_devinfo.sectors_per_track;
    idf[IDE_IDENTIFY_OFFSET_BYTES_PER_SECTOR] = m_devinfo.bytes_per_sector;
    idf[IDE_IDENTIFY_OFFSET_SECTORS_PER_TRACK] = m_devinfo.sectors_per_track;

    // \todo set on older drives
    // idf[IDE_IDENTIFY_OFFSET_BUFFER_TYPE] = 0x0003;
    // idf[IDE_IDENTIFY_OFFSET_BUFFER_SIZE_512] = 0x00C0;
    // idf[IDE_IDENTIFY_OFFSET_ECC_LONG_CMDS] = 0x0010;
    copy_id_string(&idf[IDE_IDENTIFY_OFFSET_SERIAL_NUMBER], 10, m_devconfig.ata_serial);
    copy_id_string(&idf[IDE_IDENTIFY_OFFSET_FIRMWARE_REV], 4, m_devconfig.ata_revision);
    copy_id_string(&idf[IDE_IDENTIFY_OFFSET_MODEL_NUMBER], 20, m_devconfig.ata_model);
    idf[IDE_IDENTIFY_OFFSET_MAX_SECTORS] = 0x8000 | m_devconfig.max_set_multiple;
    if (m_devconfig.max_set_multiple == 0)
    {
        idf[IDE_IDENTIFY_OFFSET_MULTI_SECTOR_VALID]  = 0;
    }
    else
    {
        idf[IDE_IDENTIFY_OFFSET_MULTI_SECTOR_VALID] = m_devconfig.max_set_multiple >= m_ata_state.multiple_mode_sectors ? 0x100 : 0x0;
        idf[IDE_IDENTIFY_OFFSET_MULTI_SECTOR_VALID] |= m_ata_state.multiple_mode_sectors;
    }
    idf[IDE_IDENTIFY_OFFSET_CAPABILITIES_1] = (m_devconfig.supports_iordy ? 1 << 11 : 0) |
                                            (1 << 10) | // iordy may be disabled
                                            (1 << 9)  ;  // Shall be set to one

    if (m_devconfig.max_udma_mode >= 0)
    {
        idf[IDE_IDENTIFY_OFFSET_CAPABILITIES_1] |= (1 << 8); // DMA supported
    }
    idf[IDE_IDENTIFY_OFFSET_PIO_MODE_ATA1] = (m_devconfig.max_pio_mode << 8);
    // \todo set on older drives
    // idf[IDE_IDENTIFY_OFFSET_OLD_DMA_TIMING_MODE] = 0x0200;
    idf[IDE_IDENTIFY_OFFSET_MODE_INFO_VALID] =  0x01;
    idf[IDE_IDENTIFY_OFFSET_MODE_INFO_VALID] |= (m_devconfig.max_udma_mode >= 0) ? 0x04 : 0x00; // UDMA support word valid
    idf[IDE_IDENTIFY_OFFSET_MODE_INFO_VALID] |= ((m_devconfig.max_pio_mode >= 3)) ? 0x02 : 0x00; // PIO support word valid
    // \todo set on older drives
    idf[IDE_IDENTIFY_OFFSET_CURRENT_CYLINDERS] = m_devinfo.current_cylinders;
    idf[IDE_IDENTIFY_OFFSET_CURRENT_HEADS] = m_devinfo.current_heads;
    idf[IDE_IDENTIFY_OFFSET_CURRENT_SECTORS_PER_TRACK] = m_devinfo.current_sectors;
    uint32_t current_sector_cap = m_devinfo.current_cylinders * m_devinfo.current_heads * m_devinfo.current_sectors;
    idf[IDE_IDENTIFY_OFFSET_CURRENT_CAPACITY_IN_SECTORS_LOW] = current_sector_cap & 0xFFFF;;
    idf[IDE_IDENTIFY_OFFSET_CURRENT_CAPACITY_IN_SECTORS_HI] = (current_sector_cap >> 16) & 0xFFFF;
    idf[IDE_IDENTIFY_OFFSET_TOTAL_SECTORS]     = lba & 0xFFFF;
    idf[IDE_IDENTIFY_OFFSET_TOTAL_SECTORS + 1] = (lba >> 16) & 0xFFFF;
    identify_swdma_modes(idf, m_devconfig.max_swdma_mode, m_ata_state.swdma_mode); // Single word DMA, words 52 and 62
    identify_mwdma_modes(idf, m_devconfig.max_mwdma_mode, m_ata_state.mwdma_mode); // Multiword DMA, words 63, 65 and 66

    idf[IDE_IDENTIFY_OFFSET_MODEINFO_PIO] = (m_devconfig.max_pio_mode >= 3) ? 1 : 0; // PIO3 supported?
    idf[IDE_IDENTIFY_OFFSET_PIO_CYCLETIME_MIN] =   ide_min_pio_cycle_time(m_ata_state.pio_mode, false); // Without IORDY
    idf[IDE_IDENTIFY_OFFSET_PIO_CYCLETIME_IORDY] = ide_min_pio_cycle_time(m_ata_state.pio_mode, true); // With IORDY

    idf[IDE_IDENTIFY_OFFSET_STANDARD_VERSION_MAJOR] = 0x0078; // Version ATAPI-6
    idf[IDE_IDENTIFY_OFFSET_STANDARD_VERSION_MINOR] = 0x0019; // Minor version rev 3a
    idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_SUPPORT_1] = 0x7004; //  Removable device command sets supported
    idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_SUPPORT_2] = 0x4000;
    idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_SUPPORT_3] = 0x4000;
    idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_ENABLED_1] = 0x7004;
    if (write_cache_supported())
    {
        // Volatile write cache, see cmd_write(). Hosts that see it enabled flush it
        // with FLUSH CACHE, which reports buffered writes that failed.
        idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_SUPPORT_1] |= 0x0020; // Write cache supported
        idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_SUPPORT_2] |= 0x1000; // FLUSH CACHE supported
        idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_ENABLED_2] |= 0x1000; // FLUSH CACHE supported
        // Bits 15:14 = 01: words 85-87 are valid. Linux ignores the write cache enabled bit without this.
        idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_INFO] |= 0x4000;
        if (m_ata_state.write_cache_enabled)
        {
            idf[IDE_IDENTIFY_OFFSET_COMMAND_SET_ENABLED_1] |= 0x0020; // Write cache enabled
        }
    }

    // Security status — advertise security feature set as available and unlocked so
    // hosts that probe ATA security during startup (e.g. Denso TSC Gen 3/4 nav units)
    // proceed to send their SECURITY_UNLOCK and get a quiet success, continuing on
    // to the data phase.
    //   0x0000 = security feature set available, device is UNLOCKED
    //   0x0001 = security feature set available, device is LOCKED
    //   0x0002 = security feature set available, device is FROZEN
    idf[IDE_IDENTIFY_OFFSET_SECURITY_STATUS] = 0x0000;

    if (m_devconfig.max_udma_mode >= 0)
    {
        // Bitmask of supported UDMA modes
        idf[IDE_IDENTIFY_OFFSET_MODEINFO_ULTRADMA] = (2 << m_devconfig.max_udma_mode) - 1;
        if (m_ata_state.udma_mode >= 0)
        {
            // Active UDMA mode
            idf[IDE_IDENTIFY_OFFSET_MODEINFO_ULTRADMA] |= (1 << (8 + m_ata_state.udma_mode));
        }
    }

    // Diagnostics results
    const ide_phy_config_t *phycfg = ide_protocol_get_config();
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


    // idf[IDE_IDENTIFY_OFFSET_PIO_CYCLETIME_MIN] = m_phy_caps.min_pio_cycletime_no_iordy; // Without IORDY
    // idf[IDE_IDENTIFY_OFFSET_PIO_CYCLETIME_IORDY] = m_phy_caps.min_pio_cycletime_with_iordy; // With IORDY

    // idf[IDE_IDENTIFY_OFFSET_NUM_CYLINDERS] = m_devinfo.cylinders;
    // idf[IDE_IDENTIFY_OFFSET_NUM_HEADS] = m_devinfo.heads;
    // idf[IDE_IDENTIFY_OFFSET_BYTES_PER_TRACK] = m_devinfo.bytes_per_sector * m_devinfo.sectors_per_track;
    // idf[IDE_IDENTIFY_OFFSET_BYTES_PER_SECTOR] = m_devinfo.bytes_per_sector;
    // idf[IDE_IDENTIFY_OFFSET_SECTORS_PER_TRACK] = m_devinfo.sectors_per_track;

    // idf[IDE_IDENTIFY_OFFSET_CURRENT_CYLINDERS] = m_devinfo.current_cylinders;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_HEADS] = m_devinfo.current_heads;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_SECTORS_PER_TRACK] = m_devinfo.current_sectors;
    // uint32_t current_sector_cap = m_devinfo.current_cylinders * m_devinfo.current_heads * m_devinfo.current_sectors;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_CAPACITY_IN_SECTORS_LOW] = current_sector_cap & 0xFFFF;;
    // idf[IDE_IDENTIFY_OFFSET_CURRENT_CAPACITY_IN_SECTORS_HI] = (current_sector_cap >> 16) & 0xFFFF;

    // uint64_t lba = capacity_lba();
    // idf[IDE_IDENTIFY_OFFSET_TOTAL_SECTORS]     = lba & 0xFFFF;
    // idf[IDE_IDENTIFY_OFFSET_TOTAL_SECTORS + 1] = (lba >> 16) & 0xFFFF;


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
            logmsg("IDERigidDevice::cmd_identify_packet_device() response write timeout");
            ide_phy_stop_transfers();
            return false;
        }
    }
    regs->error = 0;
    regs->status = IDE_STATUS_DEVRDY | IDE_STATUS_DSC;
    ide_phy_set_regs(regs);
    return true;
}

bool IDERigidDevice::cmd_set_multiple_mode(ide_registers_t *regs)
{
    uint8_t block_count = regs->sector_count;

    if (block_count == 0)
    {
        dbgmsg("-- Disable MULTIPLE_MODE");
        m_ata_state.multiple_mode_sectors = 0;
    }
    else if ((block_count & (block_count - 1)) != 0)
    {
        // Block count must be a power of two, abort and disable READ/WRITE MULTIPLE
        dbgmsg("-- Host requested MULTIPLE_MODE = ", (int)block_count, ", which is not a power of two");
        m_ata_state.multiple_mode_sectors = 0;
        return false;
    }
    else if (block_count > m_devconfig.max_set_multiple ||
             block_count > (m_devconfig.max_blocksize / m_devinfo.bytes_per_sector))
    {
        dbgmsg("-- Host requested unsupported MULTIPLE_MODE = ", (int)block_count,
               ", max is ", (int)m_devconfig.max_set_multiple);
        m_ata_state.multiple_mode_sectors = 0;
        return false;
    }
    else
    {
        dbgmsg("-- Set MULTIPLE_MODE = ", (int) regs->sector_count, " sectors");
        m_ata_state.multiple_mode_sectors = regs->sector_count;
    }

    regs->error = 0;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}


bool IDERigidDevice::cmd_recalibrate(ide_registers_t *regs)
{

    regs->lba_low = is_lba_mode(regs) ? 0 : 1;
    regs->lba_high = 0;
    regs->lba_mid =  0;
    regs->device &= 0xF0;
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDERigidDevice::cmd_standby(ide_registers_t *regs)
{
    if (regs->command == IDE_CMD_STANDBY_96H || regs->command == IDE_CMD_STANDBY_E2H)
    {
        dbgmsg("-- Standby command is a stub, timeout value of ", regs->sector_count, " ignored. Signaling INTRQ and device ready");
    }
    else
    {
        dbgmsg("-- Standby immediate command is a stub, signaling INTRQ and device ready");
    }
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDERigidDevice::cmd_idle(ide_registers_t *regs)
{
    if (regs->command == IDE_CMD_IDLE_97H || regs->command == IDE_CMD_IDLE_E3H)
    {
        dbgmsg("Idle command is a stub, timeout value of ", regs->sector_count, " ignored.");
    }
    else
    {
        dbgmsg("Idle immediate command is a stub, signaling INTRQ and device ready");
    }
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDERigidDevice::cmd_check_power_mode(ide_registers_t *regs)
{
    regs->sector_count = 0xFF; // Result value
    dbgmsg("Check Power Mode command is a stub, always reports as Active mode or Idle mode (0xFF).");
    ide_phy_set_regs(regs);
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

bool IDERigidDevice::cmd_get_media_status(ide_registers_t *regs)
{
    if (!m_image)
    {
        // No media
        regs->error = 0x02;
    }
    else if (!m_image->writable())
    {
        // Write-protected
        regs->error = 0x40;
    }
    else
    {
        // Ready
        regs->error = 0x00;
    }

    ide_phy_set_regs(regs);

    if (regs->error == 0)
    {
        // Normal status "all ready"
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    }
    else
    {
        // Error status when any condition is set
        ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
    }

    return true;
}


bool IDERigidDevice::cmd_stubbed(ide_registers_t *regs)
{
    dbgmsg("-- ATA command stubbed (DEV", m_devconfig.dev_index, ")");
    ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    return true;
}

void IDERigidDevice::handle_event(ide_event_t evt)
{
    if (evt == IDE_EVENT_HWRST || evt == IDE_EVENT_SWRST)
    {
        if (evt == IDE_EVENT_HWRST)
        {
            // Hardware reset disables all DMA, unless the force_dma_mode setting enables a mode
            m_ata_state.udma_mode = -1;
            m_ata_state.mwdma_mode = -1;
            m_ata_state.swdma_mode = -1;
            apply_force_dma_mode(m_ata_state.udma_mode, m_ata_state.mwdma_mode, m_ata_state.swdma_mode);
        }

        if (evt == IDE_EVENT_HWRST || m_ata_state.revert_to_poweron)
        {
            // Back to the power-on write cache setting. A write still in progress
            // completes before the next SD card access either way.
            m_ata_state.write_cache_enabled = write_cache_supported() && m_devconfig.write_cache;
        }
        if (evt == IDE_EVENT_HWRST)
        {
            m_ata_state.revert_to_poweron = false;
        }
        m_devinfo.seek_executed = false;
        set_device_signature(nullptr, 0, true);
    }
}

// Set non-packet device signature values to PHY registers
// See T13/1410D revision 3a section 9.12 Signature and persistence
bool IDERigidDevice::set_device_signature(ide_registers_t* regs, uint8_t error, bool was_reset)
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
        regs->status = IDE_STATUS_DEVRDY | IDE_STATUS_DSC;
    }

    // We might not be the currently selected device, so specify index when
    // setting the registers.
    ide_phy_set_regs(regs, m_devconfig.dev_index);

    if (!was_reset)
    {
        // Command complete
        if (error == IDE_ERROR_ABORT)
            ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
        else
            ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
    }

    return true;
}

// Set non-packet device signature values to PHY registers
// See T13/1410D revision 3a section 9.12 Signature and persistence
void IDERigidDevice::fill_device_signature(ide_registers_t *regs)
{
    regs->lba_low = 0x01;
    regs->lba_mid = 0x00;
    regs->lba_high = 0x00;
    regs->sector_count = 0x01;
    regs->device = 0x00;
}

void IDERigidDevice::lba2chs(const uint32_t lba, uint16_t &cylinder, uint8_t &head, uint8_t &sector)
{
    sector = (lba % m_devinfo.sectors_per_track) + 1;
    cylinder = (lba / m_devinfo.sectors_per_track) / m_devinfo.heads;
    head = (lba / m_devinfo.sectors_per_track) % m_devinfo.heads;
}

bool IDERigidDevice::ata_send_chunked_data(const uint8_t *data, size_t blocksize, size_t num_blocks)
{
    // Report data for command responses
    dbgmsg("---- ATA send ", (int)num_blocks, "x", (int)blocksize, " bytes: ",
        bytearray((const uint8_t*)data, blocksize * num_blocks));

    size_t max_blocksize = m_devconfig.max_blocksize;

    for (size_t i = 0; i < num_blocks; i++)
    {
        size_t sent = 0;
        while (sent + max_blocksize < blocksize)
        {
            // Send smaller pieces when max block size exceeded
            if (!ata_send_data_block(data + blocksize * i + sent, max_blocksize))
            {
                return false;
            }

            sent += max_blocksize;
        }

        // Send rest as single block (common case)
        if (!ata_send_data_block(data + blocksize * i + sent, blocksize))
        {
            return false;
        }
    }

    return ata_send_wait_finish();
}

ssize_t IDERigidDevice::ata_send_data(const uint8_t *data, size_t blocksize, size_t num_blocks)
{
    if (m_ata_state.data_state == ATA_DATA_WRITE &&
        blocksize == m_ata_state.blocksize &&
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
                dbgmsg("ata_send_data(): interrupted");
                return -1;
            }
        }

        return blocks_sent;
    }

    size_t max_blocksize = m_devconfig.max_blocksize;
    if (blocksize > max_blocksize)
    {
        dbgmsg("-- ata_send_data(): Block size ", (int)blocksize, " exceeds limit ", (int)max_blocksize,
               ", using ata_send_chunked_data() instead");

        if (ata_send_chunked_data(data, blocksize, num_blocks))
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
        if (ata_send_data_block(data, blocksize))
        {
            return 1;
        }
        else
        {
            return -1;
        }
    }
}

bool IDERigidDevice::ata_send_data_block(const uint8_t *data, uint16_t blocksize)
{
    // dbgmsg("---- Send data block ", (uint32_t)data, " ", (int)blocksize, " udma_mode:", m_ata_state.udma_mode);

    if (m_ata_state.data_state != ATA_DATA_WRITE || blocksize != m_ata_state.blocksize)
    {
        ata_send_wait_finish();
        m_ata_state.blocksize = blocksize;
        m_ata_state.data_state = ATA_DATA_WRITE;

        // Start data transfer
        int udma_mode = (m_ata_state.dma_requested ? m_ata_state.udma_mode : -1);
        int mwdma_mode = (m_ata_state.dma_requested ? m_ata_state.mwdma_mode : -1);
        int swdma_mode = (m_ata_state.dma_requested ? m_ata_state.swdma_mode : -1);
        if (m_ata_state.datain_track_sectors > 0)
        {
            // Only the first transfer start of each image read tracks sectors.
            // Tracking is used for PIO transfers only.
            uint32_t sectors_per_block = blocksize / m_devinfo.bytes_per_sector;
            ide_phy_start_ata_write(blocksize, udma_mode, m_ata_state.datain_track_sectors, sectors_per_block);
            m_ata_state.datain_track_sectors = 0;
        }
        else
        {
            ide_phy_start_write(blocksize, udma_mode, mwdma_mode, swdma_mode);
        }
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
                logmsg("IDERigidDevice::ata_send_data_block() data write timeout");
                return false;
            }
            if (ide_phy_is_command_interrupted())
            {
                dbgmsg("IDERigidDevice::ata_send_data_block() interrupted");
                return false;
            }
        }

        ide_phy_write_block(data, blocksize);
    }

    if (m_devconfig.block_read_delay_us > 0)
    {
        // Simulate slow drives of late 1980s which only have buffer space
        // for a single sector. Indication of needing this delay is typically
        // multi-sector reads getting stuck but single-sector reads working.
        ata_send_wait_finish();
        delayMicroseconds(m_devconfig.block_read_delay_us);
    }

    return true;
}

bool IDERigidDevice::ata_send_wait_finish()
{
    // Wait for transfer to finish
    uint32_t start = millis();
    while (!ide_phy_is_write_finished())
    {
        platform_poll();
        if ((uint32_t)(millis() - start) > 10000)
        {
            logmsg("IDERigidDevice::ata_send_wait_finish() data write timeout");
            ide_phy_print_debug();

            // Stop the transfer so that the PHY can interrupt host for the error, it cannot
            // assert INTRQ in the middle of a Multiword DMA transfer
            ide_phy_stop_transfers();
            return false;
        }

        if (ide_phy_is_command_interrupted())
        {
            if (ide_phy_is_ata_write_complete())
            {
                // The PHY completed the command after the last sector and host has already
                // issued the next command while this loop was polling. Not an interruption.
                return true;
            }

            dbgmsg("IDERigidDevice::ata_send_wait_finish() interrupted");
            return false;
        }
    }
    return true;
}


bool IDERigidDevice::ata_recv_data(uint8_t *data, size_t blocksize, size_t num_blocks, bool first_xfer, bool last_xfer)
{
    // dbgmsg("---- Receive data blocks ", (int)num_blocks, " size ", (int)blocksize, " first: ", first_xfer, " last: ", last_xfer);

    int udma_mode = (m_ata_state.dma_requested ? m_ata_state.udma_mode : -1);
    int mwdma_mode = (m_ata_state.dma_requested ? m_ata_state.mwdma_mode : -1);
    int swdma_mode = (m_ata_state.dma_requested ? m_ata_state.swdma_mode : -1);
    size_t max_blocksize = m_devconfig.max_blocksize;
    if (blocksize > max_blocksize)
    {
        // Have to split the blocks for phy
        size_t split = (blocksize + max_blocksize - 1) / max_blocksize;
        assert(blocksize % split == 0);
        blocksize /= split;
        num_blocks *= split;
    }
    else if (udma_mode >= 0 || mwdma_mode >= 0 || swdma_mode >= 0)
    {
        // Combine blocks for better performance
        // This is not possible for ATA in PIO mode because the PHY needs to give IRQ
        // after each data block.
        while (blocksize * 2 <= max_blocksize && (num_blocks & 1) == 0)
        {
            blocksize *= 2;
            num_blocks >>= 1;
        }
    }

    // Start data transfer for first block
    ide_phy_start_ata_read(blocksize, udma_mode, mwdma_mode, swdma_mode, num_blocks);

    // Receive blocks
    for (size_t i = 0; i < num_blocks; i++)
    {
        uint32_t start = millis();
        while (!ide_phy_can_read_block())
        {
            if ((uint32_t)(millis() - start) > 10000)
            {
                logmsg("IDERigidDevice::ata_recv_data read timeout on block ", (int)(i + 1), "/", (int)num_blocks);
                ide_phy_print_debug();
                ide_phy_stop_transfers();
                return false;
            }

            if (ide_phy_is_command_interrupted())
            {
                dbgmsg("IDERigidDevice::ata_recv_data() interrupted on block ", (int)(i + 1), "/", (int)num_blocks,
                       " of ", (int)blocksize, " bytes");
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
        // dbgmsg("Reading datablock ", (int)i, " continue ", continue_transfer);
        ide_phy_ata_read_block(data + blocksize * i, blocksize, continue_transfer);
    }

    ide_phy_stop_transfers(&m_ata_state.crc_errors);
    if (m_ata_state.crc_errors > 0)
    {
        // Return false to stop writing incorrect data to drive
        logmsg("IDERigidDevice::ata_recv_data UDMA checksum or Multiword DMA errors: ", (int)m_ata_state.crc_errors);
        return false;
    }
    return true;
}

bool IDERigidDevice::ata_recv_data_block(uint8_t *data, uint16_t blocksize)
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
    int udma_mode = (m_ata_state.dma_requested ? m_ata_state.udma_mode : -1);
    int mwdma_mode = (m_ata_state.dma_requested ? m_ata_state.mwdma_mode : -1);
    int swdma_mode = (m_ata_state.dma_requested ? m_ata_state.swdma_mode : -1);
    ide_phy_start_read(blocksize, udma_mode, mwdma_mode, swdma_mode);

    uint32_t start = millis();
    while (!ide_phy_can_read_block())
    {
        if ((uint32_t)(millis() - start) > 10000)
        {
            logmsg("IDERigidDevice::atapi_recv_data_block(", (int)blocksize, ") read timeout");
            ide_phy_stop_transfers();
            return false;
        }

        if (ide_phy_is_command_interrupted())
        {
            dbgmsg("IDERigidDevice::atapi_recv_data_block() interrupted");
            return false;
        }
    }

    if (m_devconfig.block_write_delay_us > 0)
    {
        delayMicroseconds(m_devconfig.block_write_delay_us);
    }

    ide_phy_read_block(data, blocksize);
    ide_phy_stop_transfers();

    return true;
}

void IDERigidDevice::poll()
{
    // Set DSC (disk seek complete) after delay to simulate hdd seek time.
    if (m_devinfo.seek_executed && (uint32_t)(millis() - m_devinfo.seek_start_time_ms) >= m_devinfo.seek_delay_ms)
    {
        m_devinfo.seek_executed = false;
        ide_registers_t regs = {0};
        ide_phy_get_regs(&regs);
        if (regs.status & IDE_STATUS_BSY)
        {
            ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
            dbgmsg("-- IDERigidDevice::poll() seek completed set");
        }
        else
        {
            dbgmsg("-- IDERigidDevice::poll() seek completed but status reg wasn't BSY, current status: ", (int)regs.status);
        }
    }
}

// IDEImage implementation calls this when new data is available from file.
// This will send the data to IDE bus.
ssize_t IDERigidDevice::read_callback(const uint8_t *data, size_t blocksize, size_t num_blocks)
{
    platform_poll();
    ssize_t blocks_sent = ata_send_data(data, blocksize, num_blocks);
    if (blocks_sent > 0)
        g_ide_activity.add_read(m_devconfig.dev_index, blocks_sent * blocksize);
    return blocks_sent;
}

// Called by IDEImage to request reception of more data from IDE bus
ssize_t IDERigidDevice::write_callback(uint8_t *data, size_t blocksize, size_t num_blocks, bool first_xfer, bool last_xfer)
{
    if (ata_recv_data(data, blocksize, num_blocks, first_xfer, last_xfer))
    {
        g_ide_activity.add_write(m_devconfig.dev_index, num_blocks * blocksize);
        return num_blocks;
    }
    else
    {
        logmsg("IDERigidDevice::write_callback(", (int)blocksize, ", ", (int)num_blocks, ") failed");
        return -1;
    }
}
