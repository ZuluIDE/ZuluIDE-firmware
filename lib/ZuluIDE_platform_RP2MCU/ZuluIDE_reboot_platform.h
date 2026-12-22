/**
 * ZuluIDE™ - Copyright (c) 2026 Rabbit Hole Computing™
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

#pragma once

enum class reboot_cmd_t
{
    NONE,
    NORMAL,
    MSC,
    UF2
};

// Basic reset of the MCU
void platform_reset_mcu();

// Start the reboot process
void platform_start_reboot(reboot_cmd_t mode);

// Check if the last reboot was for the mass storage controller mode
bool platform_rebooted_into_msc();

// Standard reboot should bypass auto MSC booting
bool platform_rebooted_standard();

// Clear the reboot request checked by the two functions above, so that it applies
// only to the boot it was made for. The watchdog scratch register survives every
// reset except power-on, so otherwise a later watchdog or debugger reset repeats it.
void platform_clear_reboot_request();
