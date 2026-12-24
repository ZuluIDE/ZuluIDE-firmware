/**
 * ZuluIDE™ - Copyright (c) 2024 Rabbit Hole Computing™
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

#include <string>
#include <memory>
#include <vector>

#include "device_status.h"
#include "../images/image.h"

namespace zuluide::status {

  class SystemStatus {
  public:
    SystemStatus();
    SystemStatus(const SystemStatus& src);
    SystemStatus(SystemStatus&& src);
    SystemStatus& operator= (SystemStatus&& src);
    SystemStatus& operator= (const SystemStatus& src);
    void SetDeviceStatus(std::unique_ptr<IDeviceStatus> value);
    void SetIsPrimary(bool value);
    bool IsPrimary() const;    
    template <class T> const T& GetDeviceStatus() const;
    drive_type_t GetDeviceType() const;
    
    void SetFirmwareVersion(std::string&& frmVer);
    void SetLoadedImage(std::unique_ptr<zuluide::images::Image> image);
    const zuluide::images::Image& GetLoadedImage() const;
    bool HasLoadedImage() const;
    bool LoadedImagesAreEqual(const SystemStatus& src) const;
    bool HasCurrentImage() const;

    /***
        Dual device mode: the image of the second emulated IDE device. That device is
        always a hard drive and sits on the other position of the IDE channel from the
        main device: device 0 when IsPrimary() is false, otherwise device 1.
     **/
    void SetSecondDeviceImage(std::unique_ptr<zuluide::images::Image> image);
    const zuluide::images::Image& GetSecondDeviceImage() const;
    bool HasSecondDeviceImage() const;
    bool SecondDeviceImagesAreEqual(const SystemStatus& src) const;

    /***
        Whether the dual device mode's second device is configured. Unlike its image,
        this is kept while the SD card is removed.
     **/
    void SetHasSecondDevice(bool value);
    bool HasSecondDevice() const;

    /***
        True when every emulated IDE device is a hard drive. The second device of the
        dual device mode is always a hard drive, so this only depends on the main device.
     **/
    bool IsHardDriveOnly() const;

    /***
        True when two hard drives are configured: the main device and the second device.
     **/
    bool HasTwoHardDrives() const;

    const std::string& GetFirmwareVersion() const;

    bool IsCardPresent() const;
    void SetIsCardPresent(bool value);

    bool IsPreventRemovable() const;
    void SetIsPreventRemovable(bool disabled);

    bool IsDeferred() const;
    void SetIsDeferred(bool defer);

    bool IsEject() const;
    void SetIsEject(bool eject);

    std::string ToJson() const;
  private:
    std::unique_ptr<IDeviceStatus> primary;
    std::string firmwareVersion;
    std::unique_ptr<zuluide::images::Image> loadedImage;
    std::unique_ptr<zuluide::images::Image> secondDeviceImage;
    bool hasSecondDevice = false;
    bool isCardPresent;
    bool isPrimary;
    bool isPreventRemovable;
    bool isDeferred;
    bool isEject;
  };
}
