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

#include "ZuluIDE.h"
#include "ZuluIDE_config.h"
#include "ide_protocol.h"
#include "ide_phy.h"
#include "ide_constants.h"
#include <minIni.h>
#include <stdio.h>

// Map from command index for command name for logging
static const char *get_ide_command_name(uint8_t cmd)
{
    switch (cmd)
    {
#define CMD_NAME_TO_STR(name, code) case code: return #name;
    IDE_COMMAND_LIST(CMD_NAME_TO_STR)
#undef CMD_NAME_TO_STR
        default: return "UNKNOWN_CMD";
    }
}

// ATA/ATAPI 6 Device 0 state machine section 9.10 - T13 1410D
enum exec_dev_diag_state_t
{
    EXEC_DEV_DIAG_STATE_IDLE = 0,
    EXEC_DEV_DIAG_STATE_WAIT,
    EXEC_DEV_DIAG_STATE_SAMPLE,
    EXEC_DEV_DIAG_STATE_SET_STATUS

};

static exec_dev_diag_state_t g_exec_dev_diag_state;
static ide_phy_config_t g_ide_config;
static IDEDevice *g_ide_devices[2];
static ide_event_t g_last_reset_event;
static uint32_t g_last_reset_time;
static bool g_drive1_detected;
uint8_t g_ide_signals;
static uint32_t g_last_event_time;
static ide_event_t g_last_event;
static ide_registers_t g_prev_ide_regs;
static bool g_ide_reset_after_init_done;

bool g_ignore_cmd_interrupt;

static void do_phy_config()
{
    if (g_ide_devices[1] == NULL)
    {
        bool force_drive1 = ini_getbool("IDE", "has_drive1", false, CONFIGFILE);
        bool force_no_drive1 = !ini_getbool("IDE", "has_drive1", true, CONFIGFILE);

        if (force_drive1 && !g_drive1_detected)
        {
            dbgmsg("-- Config has_drive1=1, forcing second drive presence");
            g_drive1_detected = true;
        }
        else if (force_no_drive1 && g_drive1_detected)
        {
            dbgmsg("-- Config has_drive1=0, forcing second drive absence");
            g_drive1_detected = false;
        }
    }

    g_ide_config.enable_dev0 = (g_ide_devices[0] != NULL);
    g_ide_config.enable_dev1 = (g_ide_devices[1] != NULL);
    g_ide_config.enable_dev1_zeros = (g_ide_devices[0] != NULL)
                                    && (g_ide_devices[1] == NULL)
                                    && (g_ide_devices[0]->is_packet_device())
                                    && !g_drive1_detected;
    g_ide_config.atapi_dev0 = (g_ide_devices[0] != NULL) && (g_ide_devices[0]->is_packet_device());
    g_ide_config.atapi_dev1 = (g_ide_devices[1] != NULL) && (g_ide_devices[1]->is_packet_device());
    // \todo if the code base support two devices, make `disable_iordy` a per device setting
    g_ide_config.disable_iordy = ((g_ide_devices[0] != NULL) && (g_ide_devices[0]->disables_iordy()))
                                 || ((g_ide_devices[1] != NULL) && (g_ide_devices[1]->disables_iordy()));
    bool default_intrq = ((g_ide_devices[0] != NULL) && (g_ide_devices[0]->atapi_intrq_default_on()))
                                 || ((g_ide_devices[1] != NULL) && (g_ide_devices[1]->atapi_intrq_default_on()));
    g_ide_config.enable_packet_intrq = ini_getbool("IDE", "atapi_intrq", default_intrq, CONFIGFILE);
    g_ide_config.disable_iocs16 = ini_getbool("IDE", "disable_iocs16", false, CONFIGFILE);
    g_ide_config.early_write_address = ini_getbool("IDE", "early_write_address", false, CONFIGFILE);

    if (g_ide_config.enable_dev0 && g_ide_config.enable_dev1_zeros)
    {
        dbgmsg("-- IDE PHY reset, operating as primary drive without secondary drive");
    }
    else if (g_ide_config.enable_dev0 && !g_ide_config.enable_dev1)
    {
        dbgmsg("-- IDE PHY reset, operating as primary drive");
    }
    else if (g_ide_config.enable_dev1 && !g_ide_config.enable_dev0)
    {
        dbgmsg("-- IDE PHY reset, operating as secondary drive");
    }
    else
    {
        dbgmsg("-- IDE PHY reset, operating as two drives");
    }

    ide_phy_config(&g_ide_config);
}

const ide_phy_config_t *ide_protocol_get_config()
{
    return &g_ide_config;
}

void ide_protocol_init(IDEDevice *primary, IDEDevice *secondary)
{
    g_ide_devices[0] = primary;
    g_ide_devices[1] = secondary;

    if (primary) primary->initialize(0);
    if (secondary) secondary->initialize(1);

    do_phy_config();
    g_ide_reset_after_init_done = false;
}


void ide_protocol_poll()
{
    ide_event_t evt = ide_phy_get_events();
    ide_registers_t regs = {};

    if (!g_ide_reset_after_init_done)
    {
        evt = IDE_EVENT_HWRST;
        g_ide_reset_after_init_done = true;
    }

    if (evt != IDE_EVENT_NONE)
    {
        static bool check_disabled_led_once = false;
        if (!check_disabled_led_once && evt == IDE_EVENT_CMD )
        {
            if (!platform_is_led_enabled() && ini_getbool("IDE", "reenable_led_after_bus_activity", false, CONFIGFILE))
            {
                dbgmsg("-- Re-enabling status LED after bus activity");
                platform_enable_led();
            }
            check_disabled_led_once = true;
        }

        LED_ON();

        if (evt == IDE_EVENT_CMD)
        {
            ide_phy_get_regs(&regs);

            uint8_t cmd = regs.command;
            if (cmd == IDE_CMD_EXECUTE_DEVICE_DIAGNOSTIC)
            {
                ide_phy_set_signals(0);
                regs.device &= ~IDE_DEVICE_DEV;
                ide_phy_set_regs(&regs);
                g_last_event_time = millis();
                g_last_event = IDE_EVENT_CMD_EXE_DEV_DIAG;

                if (g_ide_config.enable_dev0)
                {
                    // If we are drive 0 and there is external drive 1, we must sample PDIAG.
                    // Otherwise we can complete the command.
                    if (g_drive1_detected && !g_ide_config.enable_dev1)
                    {
                        g_exec_dev_diag_state = EXEC_DEV_DIAG_STATE_WAIT;
                    }
                    else
                    {
                        g_exec_dev_diag_state = EXEC_DEV_DIAG_STATE_SET_STATUS;
                    }
                }
                else
                {
                    // Assert PDIAG to indicate to drive 0 that we passed diagnostics
                    // This is cleared after first command.
                    ide_phy_set_signals(g_ide_signals | IDE_SIGNAL_PDIAG);
                }

                dbgmsg("IDE Command: ", cmd, " ", get_ide_command_name(cmd),
                    " (device ", regs.device,
                    ", dev_ctrl ", regs.device_control,
                    ", feature ", regs.feature,
                    ", sector_count ", regs.sector_count,
                    ", lba ", regs.lba_high, " ", regs.lba_mid, " ", regs.lba_low, ")"
                    );

                return;
            }

            int selected_device = (regs.device >> 4) & 1;
            IDEDevice *device = g_ide_devices[selected_device];

            // Show the selected transfer mode for DMA commands and ATAPI packets.
            // Bit 0 of the feature register selects DMA data transfer for ATAPI packets.
            char transfer_mode[8] = "";
            if (g_log_debug && device)
            {
                bool is_dma_cmd = (cmd == IDE_CMD_READ_DMA  || cmd == IDE_CMD_READ_DMA_WOUT_RETRY  || cmd == IDE_CMD_READ_DMA_EXT ||
                                   cmd == IDE_CMD_WRITE_DMA || cmd == IDE_CMD_WRITE_DMA_WOUT_RETRY || cmd == IDE_CMD_WRITE_DMA_EXT ||
                                   (cmd == IDE_CMD_PACKET && (regs.feature & 0x01)));
                bool is_pio_packet = (cmd == IDE_CMD_PACKET && !(regs.feature & 0x01));
                if (is_dma_cmd)
                {
                    int udma_mode = device->get_udma_mode();
                    int mwdma_mode = device->get_mwdma_mode();
                    int swdma_mode = device->get_swdma_mode();
                if (udma_mode >= 0)
                    snprintf(transfer_mode, sizeof(transfer_mode), " [U%d]", udma_mode);
                else if (mwdma_mode >= 0)
                    snprintf(transfer_mode, sizeof(transfer_mode), " [MW%d]", mwdma_mode);
                else if (swdma_mode >= 0)
                    snprintf(transfer_mode, sizeof(transfer_mode), " [SW%d]", swdma_mode);
                else
                        snprintf(transfer_mode, sizeof(transfer_mode), " [-]");
                }
                else if (is_pio_packet)
                {
                    snprintf(transfer_mode, sizeof(transfer_mode), " [P%d]", device->get_pio_mode());
                }
            }

            dbgmsg("IDE Command for DEV", selected_device, ": ", cmd, " ", get_ide_command_name(cmd), transfer_mode,
                " (device ", regs.device,
                ", dev_ctrl ", regs.device_control,
                ", feature ", regs.feature,
                ", sector_count ", regs.sector_count,
                ", lba ", regs.lba_high, " ", regs.lba_mid, " ", regs.lba_low, ")"
                );

            if (!device)
            {
                // NOTE: The IDE PHY only sets IDE_EVENT_CMD if the selected device is enabled in
                // g_ide_config. Getting here would mean that host changed registers again
                // before we got around to handling the command. This shouldn't normally happen.
                // Reporting error to host is more likely to result in quick recovery rather than
                // host hanging waiting for a response that is never coming.
                logmsg("-- Command was for a device that is not present - reporting failure");
                regs.error = IDE_ERROR_ABORT;
                ide_phy_set_regs(&regs);
                ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
                return;
            }

            regs.error = 0;
            ide_phy_set_signals(g_ide_signals | IDE_SIGNAL_DASP); // Set motherboard IDE status led
            bool status = device->handle_command(&regs);
            ide_phy_set_signals(g_ide_signals);

            if (!status)
            {
                logmsg("-- Command handler failed for ", get_ide_command_name(cmd), " (DEV", selected_device, ")");
                regs.error = IDE_ERROR_ABORT;
                ide_phy_set_regs(&regs);
                ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | IDE_STATUS_ERR);
            }
            // \todo figure out if possibly reading the status from the FPGA is causing
            // `ide_phy_is_command_interrupted` to crash the board on certain IDE controllers
            // else if (ide_phy_is_command_interrupted())
            // {
            //     logmsg("-- Command was interrupted");
            //     regs.error = IDE_ERROR_ABORT;
            //     ide_phy_set_regs(&regs);
            //     ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_ERR);
            // }
            else if (regs.error)
            {
                dbgmsg("-- Command ", get_ide_command_name(cmd), " completed with error status ", regs.error);
            }
            else
            {
                dbgmsg("-- Command complete");
            }
        }
        else
        {
            if (evt != g_last_event || (millis() - g_last_event_time) > 5000
                || evt == IDE_EVENT_HWRST || evt == IDE_EVENT_SWRST)
            {
                switch(evt)
                {
                    case IDE_EVENT_HWRST: dbgmsg("IDE_EVENT_HWRST"); break;
                    case IDE_EVENT_SWRST: dbgmsg("IDE_EVENT_SWRST"); break;
                    case IDE_EVENT_DATA_TRANSFER_DONE: dbgmsg("IDE_EVENT_DATA_TRANSFER_DONE"); break;
                    default: dbgmsg("PHY EVENT: ", (int)evt); break;
                }
            }

            if (evt == IDE_EVENT_HWRST || evt == IDE_EVENT_SWRST)
            {
                // \todo move to a reset or init function
                g_exec_dev_diag_state = EXEC_DEV_DIAG_STATE_IDLE;

                ide_phy_reset();

                if (g_ide_devices[1])
                {
                     // Clear DEV bit in device reg within 1ms if secondary device
                    ide_phy_get_regs(&regs);
                    regs.status = IDE_STATUS_BSY;
                    regs.device &= ~IDE_DEVICE_DEV;
                    ide_phy_set_regs(&regs);
                }

                if (platform_is_dasp_on_boot())
                {
                    // keep DASP asserted from device 1 boot dip switches
                    g_ide_signals = IDE_SIGNAL_DASP;
                }
                else
                {
                    g_ide_signals = 0; // Release DASP and PDIAG
                }
                ide_phy_set_signals(g_ide_signals);

                g_last_reset_time = millis();
                g_last_reset_event = evt;

                if (g_ide_devices[0]) g_ide_devices[0]->reset();
                if (g_ide_devices[1]) g_ide_devices[1]->reset();
            }

            // If we have two devices, let primary device handle the event last
            // because it is the selected device after reset. Generally
            // this shouldn't matter if the device drivers set signature using the
            // dev_index parameter.
            if (g_ide_devices[1])
                g_ide_devices[1]->handle_event(evt);
            
            if (g_ide_devices[0])
                g_ide_devices[0]->handle_event(evt);
        }

        LED_OFF();
        g_last_event_time = millis();
        g_last_event = evt;
    }
    else if ((millis() - g_last_event_time) > 10)
    {
        // Log any changes in IDE registers
        g_last_event_time = millis();
        ide_registers_t regs = {};
        ide_phy_get_regs(&regs);

        if (memcmp(&regs, &g_prev_ide_regs, sizeof(ide_registers_t)) != 0)
        {
            g_prev_ide_regs = regs;
            dbgmsg("-- IDE regs:",
                " STATUS:", regs.status,
                " CMD:", regs.command,
                " DEV:", regs.device,
                " DEVCTRL:", regs.device_control,
                " ERROR:", regs.error,
                " FEATURE:", regs.feature,
                " LBAL:", regs.lba_low,
                " LBAM:", regs.lba_mid,
                " LBAH:", regs.lba_high);
        }

        if (regs.status & IDE_STATUS_BSY)
        {
            // This can happen if the host does unexpected DATA register access.
            // Because we are not executing a command, status should be DRDY.
            dbgmsg("---- Clearing IDE busy status");
            regs.status = 0x50;
            ide_phy_set_regs(&regs);
        }
    }

    if (g_last_reset_event == IDE_EVENT_HWRST || g_last_reset_event == IDE_EVENT_SWRST)
    {
        uint32_t time_passed = millis() - g_last_reset_time;
        if (g_ide_devices[1])
        {
            // Announce our presence to primary device
            if (time_passed > 5 && g_ide_signals == 0)
            {
                // Assert DASP to indicate presence
                g_ide_signals = IDE_SIGNAL_DASP;
                ide_phy_set_signals(g_ide_signals);
            }
            else if (time_passed > 100 && g_ide_signals == IDE_SIGNAL_DASP)
            {
                ide_phy_get_regs(&regs);
                g_ide_devices[1]->fill_device_signature(&regs);
                regs.status &= ~(IDE_STATUS_ERR | IDE_STATUS_CORR | IDE_STATUS_DATAREQ | IDE_STATUS_BSY);
                if (g_ide_devices[1]->is_packet_device())
                    regs.status &= ~(IDE_STATUS_SERVICE | IDE_STATUS_DEVFAULT | IDE_STATUS_DEVRDY);
                else
                    regs.status |= (IDE_STATUS_DEVRDY | IDE_STATUS_DSC);
                regs.device_control = 0; // Should just reset IDE_DEVCTRL_SRST, but IDE_CMD_PACKET fails if it isn't cleared
                ide_phy_set_regs(&regs, 1);

                // Assert PDIAG to indicate passed diagnostics
                g_ide_signals = IDE_SIGNAL_DASP | IDE_SIGNAL_PDIAG;
                ide_phy_set_signals(g_ide_signals);
            }
            else if (time_passed > 31000 || evt == IDE_EVENT_CMD)
            {
                // Release DASP after first command or 31 secs
                platform_set_dasp_on_boot(false); // turn off after first release
                g_ide_signals = IDE_SIGNAL_PDIAG;
                ide_phy_set_signals(g_ide_signals);
                g_last_reset_event = IDE_EVENT_NONE;

            }
        }
        else if (g_last_reset_event == IDE_EVENT_HWRST)
        {
            static int8_t s_drive1_set_in_ini = -1;
            if (s_drive1_set_in_ini == -1)
            {
                s_drive1_set_in_ini = ini_haskey("IDE", "has_drive1", CONFIGFILE);
            }

            if (s_drive1_set_in_ini)
            {
                // No need to wait for DASP because the presence of drive1
                // is set by config file
                g_last_reset_event = IDE_EVENT_NONE;
            }
            else if (time_passed > 10)
            {
                // Detect presence of secondary device based on DASP signal
                uint8_t signals = ide_phy_get_signals();

                // We can be sure of detection status when DASP assertion is
                // detected or if 500 ms has passed without detection.
                if ((signals & IDE_SIGNAL_DASP) || time_passed > 500)
                {
                    bool detected = (signals & IDE_SIGNAL_DASP);

                    if (detected != g_drive1_detected)
                    {
                        if (detected)
                            dbgmsg("-- Secondary drive detected");
                        else
                            dbgmsg("-- Secondary drive not detected");

                        // Apply configuration based on whether drive1 was present
                        g_drive1_detected = detected;
                        do_phy_config();
                    }

                    g_last_reset_event = IDE_EVENT_NONE;
                }
            }
        }
    }

    if (g_last_event == IDE_EVENT_CMD_EXE_DEV_DIAG)
    {
        static bool sample_state_happened = false;
        ide_registers_t regs = {0};
        uint32_t time_passed = millis() - g_last_event_time;

        if (EXEC_DEV_DIAG_STATE_WAIT == g_exec_dev_diag_state && time_passed > 1)
        {
            g_exec_dev_diag_state = EXEC_DEV_DIAG_STATE_SAMPLE;
        }
        else if (EXEC_DEV_DIAG_STATE_SAMPLE == g_exec_dev_diag_state)
        {
            sample_state_happened = true;
            bool pdiag = !!(ide_phy_get_signals() & IDE_SIGNAL_PDIAG);
            if (pdiag)
            {
                ide_phy_get_regs(&regs);
                regs.error = 0;
                regs.error &= ~IDE_ERROR_EXEC_DEV_DIAG_DEV1_FAIL; // unset bit, DEV 1 passed
                g_exec_dev_diag_state = EXEC_DEV_DIAG_STATE_SET_STATUS;
            }
            // dev1 self test failed after 6 seconds
            else if (time_passed > 6000)
            {
                ide_phy_get_regs(&regs);
                regs.error = 0;
                regs.error |= IDE_ERROR_EXEC_DEV_DIAG_DEV1_FAIL; // set bit, DEV 1 failed
                g_exec_dev_diag_state = EXEC_DEV_DIAG_STATE_SET_STATUS;
            }
        }
        // no need to poll again if the state changed to EXEC_DEV_DIAG_STATE_SAMPLE
        if (EXEC_DEV_DIAG_STATE_SET_STATUS == g_exec_dev_diag_state)
        {
            if (sample_state_happened)
            {
                sample_state_happened = false;
            }
            else
            {
                ide_phy_get_regs(&regs);
                regs.error = 0;
            }

            // device 0 passed
            regs.error |= IDE_ERROR_EXEC_DEV_DIAG_DEV0_PASS;
            regs.device &= ~IDE_DEVICE_DEV;
            g_ide_devices[0]->fill_device_signature(&regs);
            regs.status &= ~(IDE_STATUS_ERR | IDE_STATUS_CORR | IDE_STATUS_DATAREQ);
            if (g_ide_devices[0]->is_packet_device())
                regs.status &= ~(IDE_STATUS_SERVICE | IDE_STATUS_DEVFAULT | IDE_STATUS_DEVRDY);
            g_exec_dev_diag_state = EXEC_DEV_DIAG_STATE_IDLE;
            g_last_event = IDE_EVENT_NONE;

            ide_phy_set_regs(&regs, 0);
            regs.status &= ~IDE_STATUS_BSY;
            ide_phy_assert_irq(IDE_STATUS_DEVRDY | IDE_STATUS_DSC | regs.status);
        }
    }
}

uint16_t ide_min_pio_cycle_time(uint8_t pio_mode, bool iordy_enabled)
{
    // Pio mode 3 and higher default to pio mode 2 timing if iordy is disabled
    if (!iordy_enabled && pio_mode > 2)
        pio_mode = 2;

    switch (pio_mode)
    {
        case 1: return 383;
        case 2: return 240;
        case 3: return 180;
        // Invalid modes, use slowset setting
        case 0: [[fallthrough]];
        default: return 600;
    }
}

void IDEDevice::formatDriveInfoField(char *field, int fieldsize, bool align_right)
{
    if (align_right)
    {
        // Right align and trim spaces on either side
        int dst = fieldsize - 1;
        for (int src = fieldsize - 1; src >= 0; src--)
        {
            char c = field[src];
            if (c < 0x20 || c > 0x7E) c = 0x20;
            if (c != 0x20 || dst != fieldsize - 1)
            {
                field[dst--] = c;
            }
        }
        while (dst >= 0)
        {
            field[dst--] = 0x20;
        }
    }
    else
    {
        // Left align, preserve spaces in case config tries to manually right-align
        int dst = 0;
        for (int src = 0; src < fieldsize; src++)
        {
            char c = field[src];
            if (c < 0x20 || c > 0x7E) c = 0x20;
            field[dst++] = c;
        }
        while (dst < fieldsize)
        {
            field[dst++] = 0x20;
        }
    }
}

void IDEDevice::set_ident_strings(const char* default_model, const char* default_serial, const char* default_revision)
{
    char input_str[41];
    uint16_t input_len;

    memset(input_str, '\0', 41);
    input_len = ini_gets("IDE", "ide_model", default_model, input_str, 41, CONFIGFILE);
    if (input_len > 40) input_len = 40;
    memcpy(m_devconfig.ata_model, input_str, input_len);
    formatDriveInfoField(m_devconfig.ata_model, 40, false);

    memset(input_str, '\0', 21);
    input_len = ini_gets("IDE","ide_serial", default_serial, input_str, 21, CONFIGFILE);
    if (input_len > 20) input_len = 20;
    memcpy(m_devconfig.ata_serial, input_str, input_len);
    formatDriveInfoField(m_devconfig.ata_serial, 20, false);

    memset(input_str, '\0', 9);
    input_len = ini_gets("IDE","ide_revision", default_revision, input_str, 9, CONFIGFILE);
    if (input_len > 8) input_len = 8;
    memcpy(m_devconfig.ata_revision, input_str, input_len);
    formatDriveInfoField(m_devconfig.ata_revision, 8, false);

}

#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
// The write command whose last SD card write was buffered most recently. Only one
// buffered write is in progress at a time, so a new failure belongs to this command.
static struct {
    IDEDevice *device;
    uint32_t lba;
    uint32_t reported_failures; // Failure count already turned into a pending error
} g_wrbuf_owner = {nullptr, 0, 0};
#endif

bool IDEDevice::write_cache_supported()
{
#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
    return true;
#else
    return false;
#endif
}

void IDEDevice::set_write_buffer_owner(uint32_t lba)
{
#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
    // A failure found until now belongs to the previously buffered write, because the
    // write that was just buffered completes only after the command has finished.
    check_write_buffer_failures();
    g_wrbuf_owner.device = this;
    g_wrbuf_owner.lba = lba;
#endif
}

void IDEDevice::check_write_buffer_failures()
{
#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
    uint32_t failures = platform_get_sd_write_buffer_failures();
    if (failures == g_wrbuf_owner.reported_failures)
    {
        return;
    }

    uint32_t new_failures = failures - g_wrbuf_owner.reported_failures;
    g_wrbuf_owner.reported_failures = failures;

    IDEDevice *owner = g_wrbuf_owner.device;
    if (!owner)
    {
        logmsg("ERROR: Buffered SD card write failed, but the write command that issued it is not known");
        return;
    }

    logmsg("ERROR: Buffered SD card write failed after the write command had completed: DEV",
           owner->m_devconfig.dev_index, ", command LBA ", g_wrbuf_owner.lba, ", ",
           (int)new_failures, " failure(s). Reporting it to the host.");

    if (!owner->m_write_buffer_error.pending)
    {
        // Report the first failure until the host has been told about it
        owner->m_write_buffer_error.pending = true;
        owner->m_write_buffer_error.lba = g_wrbuf_owner.lba;
    }
#endif
}

bool IDEDevice::sync_write_buffer(const char *context)
{
    bool synced = true;
#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
    synced = SD.card() && SD.card()->syncDevice();
    if (!synced)
    {
        logmsg(context, ": DEV", m_devconfig.dev_index, " SD card sync failed, error code ",
               SD.card() ? (int)SD.card()->errorCode() : -1);
    }
    check_write_buffer_failures();
#endif
    return synced;
}

void IDEDevice::initialize(int devidx)
{
    memset(&m_devconfig, 0, sizeof(m_devconfig));
    memset(&m_write_buffer_error, 0, sizeof(m_write_buffer_error));

    m_devconfig.dev_index = devidx;

    m_phy_caps = *ide_phy_get_capabilities();
    m_devconfig.max_pio_mode = ini_getl("IDE", "max_pio", 3, CONFIGFILE);
    m_devconfig.max_udma_mode = ini_getl("IDE", "max_udma", 2, CONFIGFILE);
    m_devconfig.max_mwdma_mode = ini_getl("IDE", "max_mwdma", 2, CONFIGFILE);
    m_devconfig.max_swdma_mode = ini_getl("IDE", "max_swdma", 2, CONFIGFILE);
    // READ/WRITE MULTIPLE block count must be a power of two, up to 128 sectors (IDENTIFY word 47)
    long max_set_multiple = ini_getl("IDE", "max_set_multiple", 8, CONFIGFILE);
    if (max_set_multiple < 0)
    {
        logmsg("Invalid max_set_multiple = ", (int)max_set_multiple, ", using 0 (multiple mode disabled)");
        max_set_multiple = 0;
    }
    else if (max_set_multiple > 128)
    {
        logmsg("Invalid max_set_multiple = ", (int)max_set_multiple, ", using 128");
        max_set_multiple = 128;
    }
    else if ((max_set_multiple & (max_set_multiple - 1)) != 0)
    {
        long power_of_two = 1;
        while (power_of_two * 2 <= max_set_multiple) power_of_two *= 2;
        logmsg("Invalid max_set_multiple = ", (int)max_set_multiple, ", must be a power of two, using ", (int)power_of_two);
        max_set_multiple = power_of_two;
    }
    m_devconfig.max_set_multiple = (uint8_t)max_set_multiple;
    m_devconfig.max_blocksize = ini_getl("IDE", "max_blocksize", m_phy_caps.max_blocksize, CONFIGFILE);
    m_devconfig.ide_sectors = ini_getl("IDE", "sectors", 0, CONFIGFILE);
    m_devconfig.ide_heads = ini_getl("IDE", "heads", 0, CONFIGFILE);
    m_devconfig.ide_cylinders = ini_getl("IDE", "cylinders", 0, CONFIGFILE);
    m_devconfig.access_delay = ini_getl("IDE", "access_delay", 0, CONFIGFILE);
    m_devconfig.ide_identify_gencfg = ini_getl("IDE", "identify_gencfg", 0, CONFIGFILE);
    m_devconfig.block_read_delay_us = ini_getl("IDE", "block_read_delay_us", 0, CONFIGFILE);
    m_devconfig.block_write_delay_us = ini_getl("IDE", "block_write_delay_us", 0, CONFIGFILE);
    m_devconfig.write_cache = ini_getl("IDE", "write_cache", 1, CONFIGFILE) != 0;

    g_ignore_cmd_interrupt = ini_getl("IDE", "ignore_command_interrupt", 1, CONFIGFILE);
    m_devconfig.max_udma_mode = std::min(m_phy_caps.max_udma_mode, m_devconfig.max_udma_mode);
    m_devconfig.max_mwdma_mode = std::min(m_phy_caps.max_mwdma_mode, m_devconfig.max_mwdma_mode);
    m_devconfig.max_swdma_mode = std::min(m_phy_caps.max_swdma_mode, m_devconfig.max_swdma_mode);
    m_devconfig.max_pio_mode = std::min(m_phy_caps.max_pio_mode, m_devconfig.max_pio_mode);
    m_devconfig.max_blocksize = std::min<int>(m_phy_caps.max_blocksize, m_devconfig.max_blocksize);
    m_devconfig.max_set_multiple = std::min(m_phy_caps.max_set_multiple, m_devconfig.max_set_multiple);

    parse_force_dma_mode();

    m_devconfig.supports_iordy = true;
}

void IDEDevice::parse_force_dma_mode()
{
    m_devconfig.forced_udma_mode = -1;
    m_devconfig.forced_mwdma_mode = -1;
    m_devconfig.forced_swdma_mode = -1;
    m_devconfig.force_dma_none = false;

    char setting[16] = {0};
    ini_gets("IDE", "force_dma_mode", "", setting, sizeof(setting), CONFIGFILE);
    if (setting[0] == '\0') return;

    if (strcasecmp(setting, "none") == 0)
    {
        m_devconfig.force_dma_none = true;
        return;
    }

    static const struct {
        const char *prefix;
        const char *name;
    } dma_types[3] = {
        {"udma", "UDMA"},
        {"mwdma", "Multiword DMA"},
        {"swdma", "Single word DMA"},
    };
    int *forced_mode[3] = {&m_devconfig.forced_udma_mode, &m_devconfig.forced_mwdma_mode, &m_devconfig.forced_swdma_mode};
    const int max_mode[3] = {m_devconfig.max_udma_mode, m_devconfig.max_mwdma_mode, m_devconfig.max_swdma_mode};

    for (int i = 0; i < 3; i++)
    {
        size_t prefix_len = strlen(dma_types[i].prefix);
        if (strncasecmp(setting, dma_types[i].prefix, prefix_len) != 0) continue;

        const char *number = setting + prefix_len;
        char *end = nullptr;
        long mode = strtol(number, &end, 10);
        if (end == number || *end != '\0' || mode < 0)
        {
            logmsg("ERROR: Invalid force_dma_mode = \"", setting, "\", expected none, udmaX, mwdmaX or swdmaX where X is the mode number, setting ignored");
            return;
        }

        if (max_mode[i] < 0 || mode > max_mode[i])
        {
            logmsg("ERROR: force_dma_mode = \"", setting, "\" exceeds the max ", dma_types[i].name, " mode of ", max_mode[i],
                   " (", max_mode[i] < 0 ? "disabled" : "check the max DMA settings", "), setting ignored");
            return;
        }

        *forced_mode[i] = (int)mode;
        return;
    }

    logmsg("ERROR: Invalid force_dma_mode = \"", setting, "\", expected none, udmaX, mwdmaX or swdmaX where X is the mode number, setting ignored");
}

bool IDEDevice::apply_force_dma_mode(int &udma_mode, int &mwdma_mode, int &swdma_mode)
{
    if (!m_devconfig.force_dma_none &&
        m_devconfig.forced_udma_mode < 0 && m_devconfig.forced_mwdma_mode < 0 && m_devconfig.forced_swdma_mode < 0)
        return false;

    // For "none" all forced modes are -1, disabling DMA

    udma_mode = m_devconfig.forced_udma_mode;
    mwdma_mode = m_devconfig.forced_mwdma_mode;
    swdma_mode = m_devconfig.forced_swdma_mode;
    return true;
}

void IDEDevice::post_image_setup()
{
    logmsg("Device ", m_devconfig.dev_index, " configuration:");
    print_device_config();
}

void IDEDevice::identify_mwdma_modes(uint16_t *idf, int max_mode, int active_mode)
{
    // Minimum cycle time t0 of Multiword DMA modes 0..2, ATA-3 table 23
    static const uint16_t cycletime_ns[3] = {480, 150, 120};

    if (max_mode < 0) return;
    if (max_mode > m_devconfig.max_mwdma_mode) max_mode = m_devconfig.max_mwdma_mode;

    idf[IDE_IDENTIFY_OFFSET_CAPABILITIES_1] |= (1 << 8); // DMA supported

    // Word 63: bits 0..7 supported modes, bits 8..15 the active mode
    idf[IDE_IDENTIFY_OFFSET_MODEINFO_MULTIWORD] = (2 << max_mode) - 1;
    if (active_mode >= 0 && active_mode <= max_mode)
    {
        idf[IDE_IDENTIFY_OFFSET_MODEINFO_MULTIWORD] |= (1 << (8 + active_mode));
    }

    // Words 65..66: minimum cycle time of the fastest supported mode, and the recommended
    // cycle time, which can be the same as the transfer speed does not depend on media position.
    // Words 64..70 are valid, ATA-3 requires this for Multiword DMA mode 1 and above.
    idf[IDE_IDENTIFY_OFFSET_MULTIWORD_CYCLETIME_MIN] = cycletime_ns[max_mode];
    idf[IDE_IDENTIFY_OFFSET_MULTIWORD_CYCLETIME_REC] = cycletime_ns[max_mode];
    idf[IDE_IDENTIFY_OFFSET_MODE_INFO_VALID] |= 0x02;
}

void IDEDevice::identify_swdma_modes(uint16_t *idf, int max_mode, int active_mode)
{
    if (max_mode < 0) return;
    if (max_mode > 2) max_mode = 2;

    // Word 62: bits 0..7 supported modes, bits 8..15 the active mode (ATA-1 9.9.19)
    idf[IDE_IDENTIFY_OFFSET_MODEINFO_SINGLEWORD] = (2 << max_mode) - 1;
    if (active_mode >= 0 && active_mode <= max_mode)
    {
        idf[IDE_IDENTIFY_OFFSET_MODEINFO_SINGLEWORD] |= (1 << (8 + active_mode));
    }

    // Word 52, bits 8..15: DMA data transfer cycle timing mode (ATA-1 9.9.12), whose DMA timing
    // modes are those of Single word DMA. Hosts that do not use words 62 and 63 time DMA by it.
    idf[IDE_IDENTIFY_OFFSET_OLD_DMA_TIMING_MODE] = max_mode << 8;
}

void IDEDevice::print_device_config()
{
    logmsg("-- Max PIO mode: ", m_devconfig.max_pio_mode, " (phy max ", m_phy_caps.max_pio_mode, ")");
    logmsg("-- Max UDMA mode: ", m_devconfig.max_udma_mode, " (phy max ", m_phy_caps.max_udma_mode, ")");
    logmsg("-- Max Multiword DMA mode: ", m_devconfig.max_mwdma_mode, " (phy max ", m_phy_caps.max_mwdma_mode, ")");
    logmsg("-- Max Single word DMA mode: ", m_devconfig.max_swdma_mode, " (phy max ", m_phy_caps.max_swdma_mode, ")");
    logmsg("-- Max blocksize: ", m_devconfig.max_blocksize, " (phy max ", (int)m_phy_caps.max_blocksize, ")");

    if (m_devconfig.force_dma_none)
        logmsg("-- Forced DMA mode: none, until the host sets one with SET FEATURES");
    else if (m_devconfig.forced_udma_mode >= 0)
        logmsg("-- Forced DMA mode: UDMA mode ", m_devconfig.forced_udma_mode);
    else if (m_devconfig.forced_mwdma_mode >= 0)
        logmsg("-- Forced DMA mode: Multiword DMA mode ", m_devconfig.forced_mwdma_mode);
    else if (m_devconfig.forced_swdma_mode >= 0)
        logmsg("-- Forced DMA mode: Single word DMA mode ", m_devconfig.forced_swdma_mode);

    if (m_devconfig.ide_identify_gencfg)
        logmsg("-- ATA IDENTIFY General Configuration: ", (uint16_t) m_devconfig.ide_identify_gencfg);

    if (!g_ignore_cmd_interrupt)
    {
        logmsg("-- New commands may interrupt previous command - ignore_command_interrupt set to 0");
    }
}
