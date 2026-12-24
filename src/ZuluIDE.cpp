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

#include <SdFat.h>
#include <minIni.h>
#include <strings.h>
#include "ZuluIDE.h"
#include "ZuluIDE_config.h"
#include "ZuluIDE_platform.h"
#include "ZuluIDE_msc.h"
#include "ZuluIDE_audio.h"
#include "ZuluIDE_log.h"
#include "ide_protocol.h"
#include "ide_cdrom.h"
#include "ide_zipdrive.h"
#include "ide_removable.h"
#include "ide_rigid.h"
#include "ide_imagefile.h"
#include "ide_activity.h"
#include <ZuluControl_platform.h>
#include <ZuluIDE_reboot_platform.h>
#include "status/status_controller.h"
#include <zuluide/status/cdrom_status.h>
#include <zuluide/status/removable_status.h>
#include <zuluide/status/rigid_status.h>
#include <zuluide/status/zip_status.h>
#include <zuluide/status/device_status.h>
#include <zuluide/status/system_status.h>
#include <zuluide/images/image_iterator.h>
#include <zuluide/pipe/image_request_pipe.h>
#include <zuluide/pipe/image_response_pipe.h>
#include "control/std_display_controller.h"
#include "control/control_interface.h"
#include "ZuluIDE_create_image.h"
#include "USB.h"
#include "SerialUSB.h"

#include <zip_parser.h>

bool g_sdcard_present;
extern SdFs SD;
static FsFile g_logfile;
bool g_log_to_sd = true;

static uint32_t g_ide_buffer[IDE_BUFFER_SIZE / 4];

// The main IDE device that is controlled by e.g. eject button
static IDECDROMDevice g_ide_cdrom;
static IDEZipDrive g_ide_zipdrive;
static IDERemovable g_ide_removable;
static IDERigidDevice g_ide_rigid;
IDEImageFile g_ide_imagefile;
static IDEDevice *g_ide_device = nullptr;
static bool g_loadedFirstImage = false;
static bool g_isPrimary;

#ifdef ENABLE_DUAL_DEVICE
// The dual device mode currently only supports rigid disc as
// the second device. It can be either primary or secondary on
// the IDE bus, depending on DIP switch.
static IDEImageFile g_ide_imagefile2;
static IDERigidDevice g_ide_rigid2;
static IDEDevice *g_ide_device2;
// Which dual drive image (0 = HD0, 1 = HD1) the main device and the second device
// were given at startup, -1 when the device does not use one. Kept so the same
// images are reopened when the SD card is reinserted.
static int g_dual_main_hd = -1;
static int g_dual_second_hd = -1;
#else
static IDEDevice * const g_ide_device2 = nullptr;
#endif

zuluide::status::StatusController g_StatusController;
zuluide::pipe::ImageResponsePipe<zuluide::control::select_controller_source_t> g_ControllerImageResponsePipe;
zuluide::pipe::ImageRequestPipe<zuluide::control::select_controller_source_t> g_ControllerImageRequestPipe;
zuluide::control::StdDisplayController g_DisplayController(&g_StatusController, &g_ControllerImageRequestPipe, &g_ControllerImageResponsePipe);
zuluide::control::ControlInterface g_ControlInterface;
zuluide::status::SystemStatus g_previous_controller_status;

void status_observer(const zuluide::status::SystemStatus& current);
void loadFirstImage();
void load_image(const zuluide::images::Image& toLoad, bool insert = true);

static zuluide::ObserverTransfer<zuluide::status::SystemStatus> uiSafeStatusUpdater;

enum sniffer_mode_t {
  SNIFFER_OFF = 0,
  SNIFFER_ACTIVE = 1,
  SNIFFER_PASSIVE = 2
};

static sniffer_mode_t g_sniffer_mode;

enum class sd_card_state_t {
  NotPresent,
  Formatted,
  NoFileSystem
};


/************************************/
/* Status reporting by blinking led */
/************************************/

#define BLINK_STATUS_OK 1
#define BLINK_DEFFERED_LOADING 2
#define BLINK_ERROR_NO_IMAGES    3
#define BLINK_ERROR_NO_SD_CARD 5

static uint16_t blink_count = 0;
static uint32_t blink_start = 0;
static uint32_t blink_delay = 0;
static uint32_t blink_end_delay= 0;

bool blink_poll()
{
    bool is_blinking = true;

    if (blink_count == 0)
    {
        is_blinking = false;
    }
    else if (blink_count == 1 && ((uint32_t)(millis() - blink_start)) > blink_end_delay )
    {
        LED_OFF_OVERRIDE();
        blink_count = 0;
        is_blinking = false;
    }
    else if (blink_count > 1 && ((uint32_t)(millis() - blink_start)) > blink_delay)
    {
        if (1 & blink_count)
            LED_ON_OVERRIDE();
        else
            LED_OFF_OVERRIDE();
        blink_count--;
        blink_start = millis();
    }

    if (!is_blinking)
        platform_set_blink_status(false);
    return is_blinking;
}

void blink_cancel()
{
    blink_count = 0;
}

void blinkStatus(uint8_t times, uint32_t delay = 500, uint32_t end_delay = 1250)
{
    if (!blink_poll() && blink_count == 0)
    {
        blink_start = millis();
        blink_count = 2 * times + 1;
        blink_delay = delay / 2;
        blink_end_delay =  end_delay;
        platform_set_blink_status(true);
        LED_OFF_OVERRIDE();
    }
}

/*********************************/
/* SD card mounting              */
/*********************************/

static bool mountSDCard()
{
    static sd_card_state_t s_card_state = sd_card_state_t::NotPresent;
    // Verify that all existing files have been closed
    g_logfile.close();
    if (g_ide_cdrom.has_image()) g_ide_cdrom.set_image(nullptr);
    if (g_ide_zipdrive.has_image()) g_ide_zipdrive.set_image(nullptr);
    if (g_ide_removable.has_image()) g_ide_removable.set_image(nullptr);
    if (g_ide_rigid.has_image()) g_ide_rigid.set_image(nullptr);
#ifdef ENABLE_DUAL_DEVICE
    if (g_ide_rigid2.has_image()) g_ide_rigid2.set_image(nullptr);
#endif
    // Check for the common case, FAT filesystem as first partition
    if (platform_sd_card_init())
    {
      s_card_state = sd_card_state_t::Formatted;
      return true;
    }
    // Do we have any kind of card?
    if (!SD.card() || SD.sdErrorCode() != 0)
    {
      s_card_state = sd_card_state_t::NotPresent;
      return false;
    }

    if (s_card_state != sd_card_state_t::Formatted)
    {
      logmsg("No file system detected on the SD card");
      s_card_state = sd_card_state_t::Formatted;
    }
    return false;
}

// Checks if SD card is still present
bool poll_sd_card()
{
#ifdef SD_USE_SDIO
  return SD.card()->status() != 0 && SD.card()->errorCode() == 0;
#else
  uint32_t ocr;
  return SD.card()->readOCR(&ocr);
#endif
}

void print_sd_info()
{
    uint64_t size = (uint64_t)SD.vol()->clusterCount() * SD.vol()->bytesPerCluster();
    logmsg("SD card detected, FAT", (int)SD.vol()->fatType(),
                    " volume size: ", (int)(size / 1024 / 1024), " MB");

#if defined(HAS_SDIO_CLASS) && HAS_SDIO_CLASS
    int speed = ((SdioCard*)SD.card())->kHzSdClk();
    if (speed > 0)
    {
      logmsg("SD card communication speed: ",
        (int)((speed + 500) / 1000), " MHz, ",
        (int)((speed + 1000) / 2000), " MB/s");
    }
#endif

    cid_t sd_cid;

    if(SD.card()->readCID(&sd_cid))
    {
        logmsg("SD MID: ", (uint8_t)sd_cid.mid, ", OID: ", (uint8_t)sd_cid.oid[0], " ", (uint8_t)sd_cid.oid[1]);

        char sdname[6] = {sd_cid.pnm[0], sd_cid.pnm[1], sd_cid.pnm[2], sd_cid.pnm[3], sd_cid.pnm[4], 0};
        logmsg("SD Name: ", sdname);
        logmsg("SD Date: ", (int)sd_cid.mdtMonth(), "/", sd_cid.mdtYear());
        logmsg("SD Serial: ", sd_cid.psn());
    }
}

/*****************************/
/* Firmware update from .zip */
/*****************************/

// Check for firmware files meant for a different platform
static void check_for_unused_update_files()
{
  FsFile root = SD.open("/");
  FsFile file;
  char filename[MAX_FILE_PATH + 1];
  bool bin_files_found = false;
  while (file.openNext(&root, O_RDONLY))
  {
    if (!file.isDir())
    {
      size_t filename_len = file.getName(filename, sizeof(filename));
      if (strncasecmp(filename, "ZuluIDE", sizeof("ZuluIDE") - 1) == 0 &&
          strncasecmp(filename + filename_len - 4, ".bin", 4) == 0)
      {
        if (strncasecmp(filename, FIRMWARE_NAME_PREFIX, sizeof(FIRMWARE_NAME_PREFIX) - 1) == 0)
        {
          if (file.isReadOnly())
          {
              logmsg("The firmware file ", filename, " is read-only, the ZuluIDE will continue to update every power cycle with this SD card inserted");
          }
          else
          {
              logmsg("Found firmware file ", filename, " on the SD card, to update this ZuluIDE with the file please power cycle the board");
          }
        }
        else
        {
          bin_files_found = true;
          logmsg("Firmware update file \"", filename, "\" does not contain the board model string \"", FIRMWARE_NAME_PREFIX, "\"");
        }
      }
    }
  }
  if (bin_files_found)
  {
    logmsg("Please use the ", FIRMWARE_PREFIX ,"*.zip firmware bundle, or the proper .bin or .uf2 file to update the firmware.");
    logmsg("See ZuluIDE manual for more information");
  }
}

// When given a .zip file for firmware update, extract the file
// that matches this platform.
static void firmware_update()
{
  const char firmware_prefix[] = FIRMWARE_PREFIX;
  FsFile root = SD.open("/");
  FsFile file;
  char name[MAX_FILE_PATH + 1];
  while (1)
  {
    if (!file.openNext(&root, O_RDONLY))
    {
      file.close();
      root.close();
      return;
    }
    if (file.isDir())
      continue;

    file.getName(name, sizeof(name));
    if (strlen(name) + 1 < sizeof(firmware_prefix))
      continue;
    if ( strncasecmp(firmware_prefix, name, sizeof(firmware_prefix) -1) == 0)
    {
      break;
    }
  }

  logmsg("Found firmware package ", name);

  const uint32_t target_filename_length = sizeof(FIRMWARE_NAME_PREFIX "_2025-02-21_e4be9ed.bin") - 1;
  zipparser::Parser parser = zipparser::Parser(FIRMWARE_NAME_PREFIX, sizeof(FIRMWARE_NAME_PREFIX) - 1, target_filename_length);
  uint8_t buf[512];
  int32_t parsed_length;
  int bytes_read = 0;
  while ((bytes_read = file.read(buf, sizeof(buf))) > 0)
  {
    parsed_length = parser.Parse(buf, bytes_read);
    if (parsed_length == sizeof(buf))
       continue;
    if (parsed_length >= 0)
    {
      if (!parser.FoundMatch())
      {
        parser.Reset();
        file.seekSet(file.position() - (sizeof(buf) - parsed_length) + parser.GetCompressedSize());
      }
      else
      {
        // seek to start of compressed data in matching file
        file.seekSet(file.position() - (sizeof(buf) - parsed_length));
        break;
      }
    }
    if (parsed_length < 0)
    {
      logmsg("Filename character length of ", (int)target_filename_length , " with a prefix of ", FIRMWARE_NAME_PREFIX, " not found in ", name);
      file.close();
      root.close();
      return;
    }
  }


  if (parser.FoundMatch())
  {
    logmsg("Unzipping matching firmware with prefix: ", FIRMWARE_NAME_PREFIX);
    FsFile target_firmware;
    target_firmware.open(&root, FIRMWARE_NAME_PREFIX ".bin", O_BINARY | O_WRONLY | O_CREAT | O_TRUNC);
    uint32_t position = 0;
    while ((bytes_read = file.read(buf, sizeof(buf))) > 0)
    {
      if (bytes_read > parser.GetCompressedSize() - position)
        bytes_read =  parser.GetCompressedSize() - position;
      target_firmware.write(buf, bytes_read);
      position += bytes_read;
      if (position >= parser.GetCompressedSize())
      {
        break;
      }
    }
    // zip file has a central directory at the end of the file,
    // so the compressed data should never hit the end of the file
    // so bytes read should always be greater than 0 for a valid datastream
    if (bytes_read > 0)
    {
      target_firmware.close();
      file.close();
      root.remove(name);
      root.close();
      logmsg("Update extracted from package, rebooting MCU");
      platform_reset_mcu();
    }
    else
    {
      target_firmware.close();
      logmsg("Error reading firmware package file");
      root.remove(FIRMWARE_NAME_PREFIX ".bin");
    }
  }
  file.close();
  root.close();
}

/**************/
/* Log saving */
/**************/

void save_logfile(bool always = false)
{
    if (!g_log_to_sd || !g_logfile.isOpen())
      return;

    if(!mutex_try_enter(platform_get_log_mutex(), 0)) {
      return;
    }

    static uint32_t prev_log_pos = 0;
    static uint32_t prev_log_len = 0;
    static uint32_t prev_log_save = 0;
    uint32_t loglen = log_get_buffer_len();

    if (loglen != prev_log_len && g_sdcard_present)
    {
        // Save log at most every LOG_SAVE_INTERVAL_MS, or when half of the log buffer is unsaved.
        // With debug messages of a busy host the buffer otherwise wrapped over 0.4 s of messages
        // in every second.
        if (always || (uint32_t)(loglen - prev_log_pos) > LOGBUFSIZE / 2 ||
            (LOG_SAVE_INTERVAL_MS > 0 && (uint32_t)(millis() - prev_log_save) > LOG_SAVE_INTERVAL_MS))
        {
            g_logfile.write(log_get_buffer(&prev_log_pos));
            g_logfile.flush();

            prev_log_len = loglen;
            prev_log_save = millis();
        }
    }

    mutex_exit(platform_get_log_mutex());
}

void init_logfile()
{
    static bool first_open_after_boot = true;

    if (first_open_after_boot)
    {
        static bool read_setting = false;
        if  (!read_setting)
        {
          g_log_to_sd = ini_getbool("IDE", "log_to_sd", 1, CONFIGFILE);
          read_setting = true;
        }

        if (!g_log_to_sd)
        {
          return;
        }
        // Rotate file to LOGFILEPREV
        int log_rotate = ini_getl("IDE", "log_rotate", 1, CONFIGFILE);
        if (log_rotate == 1 || log_rotate == 2)
        {
            FsFile prev_log_file = SD.open(LOGFILE, O_RDONLY);
            if (prev_log_file.isOpen())
            {
                if (SD.exists(LOGFILEPREV))
                {
                    SD.remove(LOGFILEPREV);
                }
                prev_log_file.rename(LOGFILEPREV);
                prev_log_file.close();
            }
        }

        // Copy LOGFILEPREV to a numbered file in the LOGFILEDIR directory
        if (log_rotate == 2)
        {
            // Attempt to open or create the log rotation directory
            FsFile prev_log_file = SD.open(LOGFILEPREV, O_RDONLY);
            if (prev_log_file.isOpen())
            {
                FsFile log_dir = SD.open(LOGFILEDIR, O_RDWR);
                if (!log_dir.isOpen())
                {
                    SD.mkdir(LOGFILEDIR);
                    log_dir = SD.open(LOGFILEDIR);
                }

                if (log_dir.isOpen() && log_dir.isDir())
                {
                    char filename[32] = {0};
                    for (uint32_t i = 0; i <= 1000; i++)
                    {
                        if (i >= 1000)
                        {
                            logmsg("Rotation maximum reached, please delete files in the ", LOGFILEDIR, " directory");
                            break;
                        }
                        else
                        {
                            // format file as LOGFILEROTATE(nnn).txt
                            snprintf(filename, sizeof(filename), "%s(%03lu).txt", LOGFILEROTATE, i);
                            if (log_dir.exists(filename))
                                continue;

                            // Create and copy the file
                            FsFile destination;
                            if (destination.open(&log_dir, filename, O_CREAT | O_WRONLY))
                            {
                                // Write a copy of the LOGFILEPREV in the LOGFILEDIR directory
                                while (true)
                                {
                                    int bytes_read = prev_log_file.read(g_ide_buffer, sizeof(g_ide_buffer));
                                    if (bytes_read < 0)
                                    {
                                        logmsg("Log rotation error reading ", LOGFILEPREV, " to buffer");
                                        break;
                                    }
                                    if (bytes_read > 0)
                                    {
                                        size_t bytes_written = destination.write((void *)g_ide_buffer, bytes_read);
                                        if (bytes_written != bytes_read)
                                        {
                                            logmsg("Log rotation error writing ", LOGFILEPREV, " to ", filename);
                                            break;
                                        }
                                    }
                                    if (bytes_read != sizeof(g_ide_buffer))
                                    {
                                        break;
                                    }
                                }
                                destination.close();
                                break;
                            }
                            else
                            {
                                logmsg("Log rotation could not create ", filename, " in ", LOGFILEDIR);
                                break;
                            }
                        }
                    }
                }
                else
                {
                    logmsg("Log rotation could not open ", LOGFILEDIR, " as a directory");
                }
                log_dir.close();
            }
            prev_log_file.close();
        }
    }

    bool truncate = first_open_after_boot;

    int flags = O_WRONLY | O_CREAT | (truncate ? O_TRUNC : O_APPEND);
    g_logfile = SD.open(LOGFILE, flags);
    if (!g_logfile.isOpen())
    {
        logmsg("Failed to open log file: ", SD.sdErrorCode());
    }
    save_logfile(true);

    first_open_after_boot = false;
}

/**
 * Prefixes (hddr, zipd, etc) take priority over inferring (.iso extension) and normal files
 */
drive_type_t searchForDriveType() {
  Image::ImageType matching_type = Image::ImageType::unknown;
  Image::ImageType image_type =  Image::ImageType::unknown;
  zuluide::images::ImageIterator imgIter;
  imgIter.Reset();
  while (imgIter.MoveNext()) {
    Image image = imgIter.Get();
    const char *filename = image.GetFilename().c_str();

    if (strnlen(filename, MAX_FILE_PATH) >= 4) {
      // Check prefix to see if this uses the ZuluIDE file-prefix format.
      image_type = Image::InferImageTypeFromImagePrefix(filename);
      if ( image_type != Image::ImageType::unknown)
      {
        g_ide_imagefile.set_prefix(Image::GetImagePrefix(image_type));
        matching_type = image_type;
        break;
      }
    }

    if (image.GetImageType() == Image::ImageType::cdrom) {
      matching_type = Image::ImageType::cdrom;
    }

    image_type = Image::InferImageTypeFromExtension(filename);
    if (image_type != Image::ImageType::unknown) {
      matching_type = image_type;
    }
  }

  imgIter.Cleanup();

  return Image::ToDriveType(matching_type);
}

#ifdef ENABLE_DUAL_DEVICE
struct DualDriveImage
{
  bool found = false;
  char filename[MAX_FILE_PATH + 1] = {0};
  uint64_t size = 0;
};

static const char *const DUALDRIVE_IMAGE_PREFIX[2] = {DUALDRIVE_IMAGE_PRIMARY, DUALDRIVE_IMAGE_SECONDARY};

// Find the images of the dual drive mode, prefixed with "HD0" (images[0]) and "HD1" (images[1])
static void findDualDriveImages(DualDriveImage (&images)[2])
{
  FsFile root = SD.open("/");
  FsFile file;
  while (file.openNext(&root, O_RDONLY))
  {
    if (!file.isDir())
    {
      char filename[MAX_FILE_PATH + 1];
      if (file.getName(filename, sizeof(filename)) > MAX_FILE_PATH)
      {
        continue; // Too long filename
      }

      for (int i = 0; i < 2; i++)
      {
        if (strncasecmp(filename, DUALDRIVE_IMAGE_PREFIX[i], strlen(DUALDRIVE_IMAGE_PREFIX[i])) == 0)
        {
          if (!ImageIterator::fileIsValidImage(file, filename, true, true))
            continue;
          images[i].found = true;
          images[i].size = file.size();
          strncpy(images[i].filename, filename, sizeof(images[i].filename));
        }
      }
    }
  }
}

// Find images for configuration of dual drive mode.
// The images are prefixed with "HD0" and "HD1" 
bool setupDualDrive(std::unique_ptr<zuluide::status::IDeviceStatus> &device)
{
  DualDriveImage images[2];
  findDualDriveImages(images);
  const char *HD0_filename = images[0].filename;
  const char *HD1_filename = images[1].filename;
  uint64_t HD0_size = images[0].size;
  uint64_t HD1_size = images[1].size;
  bool found_hd0 = images[0].found;
  bool found_hd1 = images[1].found;

  if (found_hd0 && found_hd1)
  {
    dbgmsg("Operating as two drives, primary HDD ", HD0_filename, ", secondary HDD ", HD1_filename);
    g_ide_imagefile.open_file(HD0_filename);
    g_ide_imagefile.set_drive_type(DRIVE_TYPE_RIGID);
    g_ide_rigid.set_image(&g_ide_imagefile);
    g_ide_device = &g_ide_rigid;
    device = std::move(std::make_unique<zuluide::status::RigidStatus>(zuluide::status::RigidStatus::Status::NoImage));

    g_ide_imagefile2.open_file(HD1_filename);
    g_ide_imagefile2.set_drive_type(DRIVE_TYPE_RIGID);
    g_ide_rigid2.set_image(&g_ide_imagefile2);
    g_ide_device2 = &g_ide_rigid2;

    // The images are opened directly instead of through load_image(), so report them
    // to the status controller for the UI.
    g_StatusController.LoadImage(Image(HD0_filename, Image::ImageType::harddrive, HD0_size));
    g_StatusController.LoadSecondDeviceImage(Image(HD1_filename, Image::ImageType::harddrive, HD1_size));

    g_dual_main_hd = 0;
    g_dual_second_hd = 1;
    g_isPrimary = true;
    ide_protocol_init(g_ide_device, g_ide_device2);
    return true;
  }
  else if (found_hd0)
  {
    if (g_ide_device)
    {
      dbgmsg("Operating as two drives, primary HDD ", HD0_filename);

      g_ide_imagefile2.open_file(HD0_filename);
      g_ide_imagefile2.set_drive_type(DRIVE_TYPE_RIGID);
      g_ide_rigid2.set_image(&g_ide_imagefile2);
      g_ide_device2 = &g_ide_rigid2;

      g_StatusController.LoadSecondDeviceImage(Image(HD0_filename, Image::ImageType::harddrive, HD0_size));
      g_dual_second_hd = 0;

      // The "dual" device is the primary drive, normal control logic applies to the secondary drive.
      g_isPrimary = false;
      ide_protocol_init(g_ide_device2, g_ide_device);
      return true;
    }
    else
    {
      dbgmsg("Primary dual drive HDD image found, ",HD0_filename,", but no media for other device. Setting up as a single HDD on the primary channel");
      g_ide_imagefile.open_file(HD0_filename);
      g_ide_imagefile.set_drive_type(DRIVE_TYPE_RIGID);
      g_ide_rigid.set_image(&g_ide_imagefile);
      g_ide_device = &g_ide_rigid;
      device = std::move(std::make_unique<zuluide::status::RigidStatus>(zuluide::status::RigidStatus::Status::NoImage));
      g_StatusController.LoadImage(Image(HD0_filename, Image::ImageType::harddrive, HD0_size));
      g_dual_main_hd = 0;
      g_isPrimary = true;
      ide_protocol_init(g_ide_device, nullptr); // Primary device
      return true;
    }
  }
  else if (found_hd1)
  {

    if (g_ide_device)
    {
      dbgmsg("Operating as two drives, secondary HDD ", HD1_filename);

      g_ide_imagefile2.open_file(HD1_filename);
      g_ide_imagefile2.set_drive_type(DRIVE_TYPE_RIGID);
      g_ide_rigid2.set_image(&g_ide_imagefile2);
      g_ide_device2 = &g_ide_rigid2;

      g_StatusController.LoadSecondDeviceImage(Image(HD1_filename, Image::ImageType::harddrive, HD1_size));
      g_dual_second_hd = 1;

      // The "dual" device is the secondary drive, normal control logic applies to the primary drive.
      g_isPrimary = true;
      ide_protocol_init(g_ide_device, g_ide_device2);
      return true;
    }
    else
    {
      dbgmsg("Secondary dual drive HDD image found, ",HD1_filename,", but no media for other device. Setting up as a single HDD on the secondary channel");
      g_ide_imagefile.open_file(HD1_filename);
      g_ide_imagefile.set_drive_type(DRIVE_TYPE_RIGID);
      g_ide_rigid.set_image(&g_ide_imagefile);
      g_ide_device = &g_ide_rigid;
      device = std::move(std::make_unique<zuluide::status::RigidStatus>(zuluide::status::RigidStatus::Status::NoImage));
      g_StatusController.LoadImage(Image(HD1_filename, Image::ImageType::harddrive, HD1_size));
      g_dual_main_hd = 1;
      g_isPrimary = false;
      ide_protocol_init(nullptr, g_ide_device); // Secondary device
      return true;
    }
  }

  // No dual drive image found
  return false;
}
#endif


#ifdef ENABLE_DUAL_DEVICE
// Give the IDE devices their bus positions: the main device is device 0 when g_isPrimary
// is set and device 1 otherwise, the second device (if any) takes the other position.
static void initDevicePositions()
{
  if (g_isPrimary)
    ide_protocol_init(g_ide_device, g_ide_device2);
  else
    ide_protocol_init(g_ide_device2, g_ide_device);
}

// Reopen the dual drive mode images after the SD card was reinserted. The HD0/HD1 prefix
// gives the device position: when one device uses a dual drive image and the card now
// only has the image for the other position, for example HD1 instead of HD0, that device
// moves to the other position and the main device to the remaining one. Otherwise each
// device keeps its HD0/HD1 role and is only given an image with that prefix.
// Returns true when the device positions were swapped.
static bool reopenDualDriveImages()
{
  if (g_dual_main_hd < 0 && g_dual_second_hd < 0)
    return false;

  DualDriveImage images[2];
  findDualDriveImages(images);

  bool swapped = false;
  bool one_dual_drive = (g_dual_main_hd < 0) != (g_dual_second_hd < 0);
  int dual_hd = (g_dual_second_hd >= 0) ? g_dual_second_hd : g_dual_main_hd;
  if (one_dual_drive && !images[dual_hd].found && images[1 - dual_hd].found)
  {
    int new_hd = 1 - dual_hd;
    logmsg("-- Found a ", DUALDRIVE_IMAGE_PREFIX[new_hd], " image instead of ", DUALDRIVE_IMAGE_PREFIX[dual_hd],
           ", the dual drive hard drive moves to device ", new_hd);
    if (g_dual_second_hd >= 0)
    {
      g_dual_second_hd = new_hd;
      g_isPrimary = (new_hd == 1);
    }
    else
    {
      g_dual_main_hd = new_hd;
      g_isPrimary = (new_hd == 0);
    }
    initDevicePositions();
    g_StatusController.SetIsPrimary(g_isPrimary);
    swapped = true;
  }

  if (g_dual_second_hd >= 0)
  {
    const DualDriveImage &image = images[g_dual_second_hd];
    if (image.found && g_ide_imagefile2.open_file(image.filename))
    {
      logmsg("-- Reopened dual drive image \"", image.filename, "\"");
      g_ide_rigid2.set_image(&g_ide_imagefile2);
      g_StatusController.LoadSecondDeviceImage(Image(image.filename, Image::ImageType::harddrive, image.size));
    }
    else
    {
      logmsg("-- Failed to reopen the dual drive hard drive, no valid ", DUALDRIVE_IMAGE_PREFIX[g_dual_second_hd], " image found");
      blinkStatus(BLINK_ERROR_NO_IMAGES);
    }
  }

  if (g_dual_main_hd >= 0)
  {
    const DualDriveImage &image = images[g_dual_main_hd];
    if (image.found && g_ide_imagefile.open_file(image.filename))
    {
      logmsg("-- Reopened dual drive image \"", image.filename, "\"");
      g_ide_rigid.set_image(&g_ide_imagefile);
      g_StatusController.LoadImage(Image(image.filename, Image::ImageType::harddrive, image.size));
      g_previous_controller_status = g_StatusController.GetStatus();
    }
    else
    {
      logmsg("-- Failed to reopen the dual drive hard drive, no valid ", DUALDRIVE_IMAGE_PREFIX[g_dual_main_hd], " image found");
      blinkStatus(BLINK_ERROR_NO_IMAGES);
    }
  }

  return swapped;
}

// Check if a dual drive image exists
static bool hasDualDriveImagesOnly()
{
  FsFile root = SD.open("/");
  FsFile file;
  bool found_hd0 = false;
  bool found_hd1 = false;
  bool found_valid_image = false;

  while (file.openNext(&root, O_RDONLY))
  {
    char filename[MAX_FILE_PATH + 1];
    if (file.getName(filename, sizeof(filename)) > MAX_FILE_PATH)
    {
      continue; // Too long filename
    }

    if (!file.isDir())
    {
      if (strncasecmp(filename, DUALDRIVE_IMAGE_PRIMARY, strlen(DUALDRIVE_IMAGE_PRIMARY)) == 0)
      {
        found_hd0 = true;
      }
      else if (strncasecmp(filename, DUALDRIVE_IMAGE_SECONDARY, strlen(DUALDRIVE_IMAGE_SECONDARY)) == 0)
      {
        found_hd1 = true;
      }
    }

    if (zuluide::images::ImageIterator::fileIsValidImage(file, filename))
    {
      found_valid_image = true;
    }
  }
  bool drive_images_only = false;
  
  drive_images_only = found_hd0 && found_hd1;
  
  if (!drive_images_only)
    drive_images_only = found_hd0 && !found_valid_image;

  if (!drive_images_only)
    drive_images_only = found_hd1 && !found_valid_image;
  return drive_images_only;
}
#endif
/***
 * Configures the status controller. The status controller is used to
*/
void setupStatusController()
{
  g_ControllerImageRequestPipe.Reset();
  g_ControllerImageResponsePipe.Reset();
  g_ControllerImageRequestPipe.AddObserver(
    [](zuluide::pipe::ImageRequest<zuluide::control::select_controller_source_t> t)
    {
      g_ControllerImageResponsePipe.HandleRequest(t);
    }
  );
  platform_set_controller_image_response_pipe(&g_ControllerImageResponsePipe);
  g_StatusController.Reset();
  g_StatusController.SetFirmwareVersion(std::string(g_log_firmwareversion));
  g_isPrimary = (platform_get_device_id() == 0);
  char device_name[33] = {0};

  ini_gets("IDE", "device", "", device_name, sizeof(device_name), CONFIGFILE);
  std::unique_ptr<zuluide::status::IDeviceStatus> device;
  if (!g_sdcard_present) {
    logmsg("SD card not loaded, defaulting to CD-ROM");
    g_ide_imagefile.set_drive_type(drive_type_t::DRIVE_TYPE_CDROM);
  } else if (strncasecmp(device_name, "cdrom", sizeof("cdrom")) == 0) {
    g_ide_imagefile.set_drive_type(drive_type_t::DRIVE_TYPE_CDROM);
  } else if (strncasecmp(device_name, "zip100", sizeof("zip100")) == 0) {
    g_ide_imagefile.set_drive_type(drive_type_t::DRIVE_TYPE_ZIP100);
  } else if (strncasecmp(device_name, "zip250", sizeof("zip250")) == 0) {
    g_ide_imagefile.set_drive_type(drive_type_t::DRIVE_TYPE_ZIP250);
  } else if (strncasecmp(device_name, "removable", sizeof("removable")) == 0) {
    g_ide_imagefile.set_drive_type(drive_type_t::DRIVE_TYPE_REMOVABLE);
  } else if (strncasecmp(device_name, "hdd", sizeof("hdd")) == 0) {
    g_ide_imagefile.set_drive_type(drive_type_t::DRIVE_TYPE_RIGID);
  } else if (device_name[0] && g_sdcard_present) {
    logmsg("Warning device = \"", device_name ,"\" invalid, defaulting to CD-ROM");
    g_ide_imagefile.set_drive_type(drive_type_t::DRIVE_TYPE_CDROM);
  } else {
    logmsg("Selecting device type when loading first image.");
  }
    // If the device type is not setup.
  if (g_ide_imagefile.get_drive_type() == drive_type_t::DRIVE_TYPE_VIA_PREFIX) {
    drive_type_t newDriveType = searchForDriveType();
    g_ide_imagefile.set_drive_type(newDriveType);
  }

  switch (g_ide_imagefile.get_drive_type())
  {
  case DRIVE_TYPE_CDROM:
    g_ide_device = &g_ide_cdrom;
    device = std::move(std::make_unique<zuluide::status::CDROMStatus>(zuluide::status::CDROMStatus::Status::NoImage, zuluide::status::CDROMStatus::DriveSpeed::Single));
    break;
  case DRIVE_TYPE_ZIP100:
    g_ide_device = &g_ide_zipdrive;
    device = std::move(std::make_unique<zuluide::status::ZipStatus>(zuluide::status::ZipStatus::Status::NoImage, zuluide::status::ZipStatus::ZipDriveType::Zip100));
    break;
  case DRIVE_TYPE_ZIP250:
    g_ide_device = &g_ide_zipdrive;
    device = std::move(std::make_unique<zuluide::status::ZipStatus>(zuluide::status::ZipStatus::Status::NoImage, zuluide::status::ZipStatus::ZipDriveType::Zip250));
    break;
  case DRIVE_TYPE_REMOVABLE:
    g_ide_device = &g_ide_removable;
    device = std::move(std::make_unique<zuluide::status::RemovableStatus>(zuluide::status::RemovableStatus::Status::NoImage));
    break;
  case DRIVE_TYPE_RIGID:
    g_ide_device = &g_ide_rigid;
    device = std::move(std::make_unique<zuluide::status::RigidStatus>(zuluide::status::RigidStatus::Status::NoImage));
    break;
  default:
#ifdef ENABLE_DUAL_DEVICE
    if (hasDualDriveImagesOnly())
    {
      g_ide_device = nullptr;
      break;
    }
#endif
    // Defaults to CD-ROM
    g_ide_device = &g_ide_cdrom;
    g_ide_imagefile.set_drive_type(DRIVE_TYPE_CDROM);
    device = std::move(std::make_unique<zuluide::status::CDROMStatus>(zuluide::status::CDROMStatus::Status::NoImage, zuluide::status::CDROMStatus::DriveSpeed::Single));
    logmsg("Device defaulting to a CDROM drive");
    break;
  }

  g_StatusController.SetIsPreventRemovable(false);
  g_StatusController.SetIsDeferred(false);

  bool ide_protocol_init_done = false;

#ifdef ENABLE_DUAL_DEVICE
  if (setupDualDrive(device))
  {
    // Dual drive file name overrides DIP switch setting
    ide_protocol_init_done = true;
  }
#endif

  if (!ide_protocol_init_done)
  {
    if (g_isPrimary)
        ide_protocol_init(g_ide_device, nullptr); // Primary device
    else
        ide_protocol_init(nullptr, g_ide_device); // Secondary device
  }

  g_StatusController.SetHasSecondDevice(g_ide_device2 != nullptr);

  if (device) {
    g_StatusController.SetIsPrimary(g_isPrimary);
    g_StatusController.UpdateDeviceStatus(std::move(device));
  }

  // The control board only offers images that the device can use.
  g_ControllerImageResponsePipe.SetDriveTypeFilter(g_ide_imagefile.get_drive_type());

  g_StatusController.AddObserver(status_observer);

  if (platform_check_for_controller())
  {
    platform_set_device_control(&g_StatusController);
    platform_set_status_controller(&uiSafeStatusUpdater);
    platform_set_display_controller(g_DisplayController);

    g_ControlInterface.SetDisplayController(&g_DisplayController);

    platform_set_input_interface(&g_ControlInterface);

    // Propogate updates to the control interface from the UI core.
    uiSafeStatusUpdater.AddObserver([](zuluide::status::SystemStatus t) { g_DisplayController.ProcessSystemStatusUpdate(t); });
    uiSafeStatusUpdater.AddObserver([](zuluide::status::SystemStatus t) { g_ControlInterface.HandleSystemStatusUpdate(t); });

    g_DisplayController.SetMode(zuluide::control::Mode::Splash);

    // Force an update.
    g_StatusController.EndUpdate();

    // This enables system updates to start flowing to the UI from this point forward.
    uiSafeStatusUpdater.Initialize(g_StatusController, true);
  }
  else
  {
    g_StatusController.EndUpdate();
  }

  if (g_ide_device->is_removable() && ini_getbool("IDE", "no_media_on_init", 0, CONFIGFILE))
  {
    g_ide_device->set_image(nullptr);
    g_ide_device->set_loaded_without_media(true);
    g_ide_device->set_load_first_image_cb(loadFirstImage);
  }
  else
  {
    g_ide_device->set_loaded_without_media(false);
    loadFirstImage();
  }
}

static const char *deviceTypeName()
{
  if (g_ide_device == &g_ide_cdrom) return "CD-ROM";
  if (g_ide_device == &g_ide_rigid) return "hard drive";
  if (g_ide_device == &g_ide_removable) return "removable";
  if (g_ide_device == &g_ide_zipdrive) return "Zip";
  return "unknown";
}

void loadFirstImage() {
  if (!g_sdcard_present) return;
  
  bool quiet = ini_getbool("IDE", "quiet_image_parsing", 0, CONFIGFILE);
  if (!quiet) logmsg("Parsing images on the SD card");
  zuluide::images::ImageIterator imgIterator;
  bool matching_type = false;
  bool found_file = false;
  bool success = g_ide_device->has_image();
#ifdef ENABLE_DUAL_DEVICE
  if (g_dual_main_hd >= 0)
  {
    // The main device only takes its HD0/HD1 image, reopenDualDriveImages() reports
    // when it is missing. Do not search for another image.
    success = true;
  }
#endif
  if (!success && ini_getbool("IDE", "init_with_last_used_image", 1, CONFIGFILE))
  {
    imgIterator.Reset(!quiet);
    FsFile last_saved = SD.open(LASTFILE, O_RDONLY);
    if (last_saved.isOpen())
    {
      char last_used_filename[MAX_FILE_PATH + 1] = {0};
      for (size_t pos = 0; pos < sizeof(last_used_filename); pos++)
      {
        int character = last_saved.read();
        if (character < 0 || character == '\n')
        {
          break;
        }

        if (pos >= sizeof(last_used_filename) - 1)
        {
          // Filename is too long
          logmsg("Last used filename in ", LASTFILE, " is too long");
          last_used_filename[0] = '\0';
          break;
        }
        last_used_filename[pos] = (char)character;
      }
      last_saved.close();
      bool last_filename_valid = last_used_filename[0] != '\0';

      if (last_filename_valid && imgIterator.MoveToFile(last_used_filename))
      {
        found_file = true;
        Image::ImageType image_type = imgIterator.Get().GetImageType();
        // Match media image type with drive type
        switch (image_type)
        {
          case Image::ImageType::unknown:
            // unknown treat as CD-ROM media
            [[fallthrough]];
          case Image::ImageType::cdrom:
            matching_type = g_ide_device == &g_ide_cdrom;
            break;
          case Image::ImageType::harddrive:
            matching_type = g_ide_device == &g_ide_rigid;
            break;
          case Image::ImageType::removable:
            matching_type = g_ide_device == &g_ide_removable;
            break;
          case Image::ImageType::zip100:
            [[fallthrough]];
          case Image::ImageType::zip250:
            [[fallthrough]];
          case Image::ImageType::zip750:
            matching_type = g_ide_device == &g_ide_zipdrive;
            break;
          // Leave off default so we get a warning for unhandled cases
        }

        if (matching_type)
        {
          if (!quiet) logmsg("-- Loading last used image: \"", last_used_filename, "\"");

          g_loadedFirstImage = true;
          load_image(imgIterator.Get(), false);
          g_StatusController.LoadImage(imgIterator.Get());
          g_previous_controller_status = g_StatusController.GetStatus();
          success = true;
        }
      }

      if (!success && !quiet)
      {
        if (found_file && !matching_type)
        {
          logmsg("-- Last used image \"", last_used_filename, "\" incorrect media type");
        }
        else
        {
            logmsg("-- Last used image \"", last_used_filename, "\" not found");
        }
      }
    }
    quiet = true;
  }

  if (!success)
  {
    // The device type is decided once at startup and kept when the SD card is removed
    // and reinserted, so only images that the device can use are candidates: not an
    // image that is explicitly of another type (by prefix, extension or as a .cue folder).
    imgIterator.SetDriveTypeFilter(g_ide_imagefile.get_drive_type());
    imgIterator.Reset(!quiet);
    const char *prefix = g_ide_imagefile.get_prefix();
    bool loaded = false;
    if (!imgIterator.IsEmpty())
    {
      while(imgIterator.MoveNext())
      {
        // Compare by inferred drive type rather  than by an exact 4-char prefix string,
        // so every recognized alias for a type is accepted (e.g. the "zipd" and the
        //  other options "z100"/"z250").
        if (prefix[0] != '\0')
        {
          Image::ImageType prefix_type =
            Image::InferImageTypeFromImagePrefix(imgIterator.Get().GetFilename().c_str());
          if (prefix_type == Image::ImageType::unknown
            || Image::ToDriveType(prefix_type) != g_ide_imagefile.get_drive_type())
          {
            continue;
          }
        }

        logmsg("Loading first image ", imgIterator.Get().GetFilename().c_str());

        loaded = true;
        g_loadedFirstImage = true;
        load_image(imgIterator.Get(), false);
        g_StatusController.LoadImage(imgIterator.Get());
        g_previous_controller_status = g_StatusController.GetStatus();
        break;
      }
    }

    if (!loaded)
    {
      logmsg("No valid image files found for the ", deviceTypeName(), " device");
      blinkStatus(BLINK_ERROR_NO_IMAGES);
    }
  }

#ifdef ENABLE_DUAL_DEVICE
  // Perform the post image setup in order that gives reasonable
  // log messages in the dual drive configuration
  if (g_isPrimary)
  {
    if (g_ide_device && g_ide_device->has_image()) g_ide_device->post_image_setup();
    if (g_ide_device2 && g_ide_device2->has_image()) g_ide_device2->post_image_setup();
  }
  else
  {
    if (g_ide_device2 && g_ide_device2->has_image()) g_ide_device2->post_image_setup();
    if (g_ide_device && g_ide_device->has_image()) g_ide_device->post_image_setup();
  }
#else
  if (g_ide_device && g_ide_device->has_image()) g_ide_device->post_image_setup();
#endif

  imgIterator.Cleanup();
}


/*********************************/
/* Main IDE handling loop        */
/*********************************/

void clear_image() {
  // Clear any previous state
  g_ide_cdrom.set_image(nullptr);
  g_ide_zipdrive.set_image(nullptr);
  g_ide_removable.set_image(nullptr);
  g_ide_rigid.set_image(nullptr);
  g_ide_imagefile.clear();

  // Set the drive type for the image from the system state.
  if (g_ide_imagefile.get_drive_type() != drive_type_t::DRIVE_TYPE_VIA_PREFIX) {
    g_ide_imagefile.set_drive_type(g_StatusController.GetStatus().GetDeviceType());
  }
}

void status_observer(const zuluide::status::SystemStatus& current) {
  // Guard against re-entrant calls: device eject/load handlers can call back
  // into the StatusController (e.g. IDEZipDrive::eject_media calls
  // SetIsCardPresent), which synchronously re-fires this observer.
  static bool s_in_observer = false;
  if (s_in_observer) return;
  s_in_observer = true;

  // We need to check and see what changes have occurred.
  if (!current.HasLoadedImage() && current.IsEject())
  {
    g_ide_device->button_eject_media();
  }
  else if (g_ide_device->is_loaded_without_media() && current.HasLoadedImage()) {

    load_image(current.GetLoadedImage());
    g_ide_device->set_loaded_without_media(false);
    g_loadedFirstImage = true;
  }
  else if ((g_loadedFirstImage && !current.LoadedImagesAreEqual(g_previous_controller_status))) {
    // The current image has changed.
    if (current.HasLoadedImage())
    {
      // Skip if the ATAPI layer (e.g. insert_next_media) already opened this image —
      // it called g_StatusController.LoadImage() only to update ZuluControl state,
      // not to request a reload via this observer.
      char open_name[MAX_FILE_PATH + 1] = {};
      bool already_open = g_ide_imagefile.get_image_name(open_name, sizeof(open_name))
                          && current.GetLoadedImage().GetFilename() == open_name;
      if (!already_open)
        load_image(current.GetLoadedImage());
    }

  }
  g_previous_controller_status = current;
  s_in_observer = false;
}

void load_image(const zuluide::images::Image& toLoad, bool insert)
{

  if (g_loadedFirstImage && g_ide_device->set_load_deferred(toLoad.GetFilename().c_str()))
    return blinkStatus(BLINK_DEFFERED_LOADING);
  
  clear_image();

  g_ide_imagefile.open_file(toLoad.GetFilename().c_str(), false);
  if (g_ide_device) {
    if (insert)
      g_ide_device->insert_media(&g_ide_imagefile);
    else
      g_ide_device->set_image(&g_ide_imagefile);
  }

  if (ini_getbool("IDE", "init_with_last_used_image", 1, CONFIGFILE))
  {
      FsFile last_file = SD.open(LASTFILE, O_WRONLY | O_CREAT | O_TRUNC);
      if (last_file.isOpen())
        last_file.write(toLoad.GetFilename().c_str());
      last_file.close();
  }

  blinkStatus(BLINK_STATUS_OK);
}


static void zuluide_reload_config()
{
  if (ini_haskey("IDE", "debug", CONFIGFILE))
  {
    g_log_debug = ini_getbool("IDE", "debug", g_log_debug, CONFIGFILE);
    logmsg("-- Debug log setting overridden in " CONFIGFILE ", debug = ", (int)g_log_debug);
  }

  g_sniffer_mode = (sniffer_mode_t)ini_getl("IDE", "sniffer", 0, CONFIGFILE);

  if (g_sniffer_mode != SNIFFER_OFF)
  {
#ifdef PLATFORM_HAS_SNIFFER
    SD.remove("sniff.dat");
    if (platform_enable_sniffer("sniff.dat", g_sniffer_mode == SNIFFER_PASSIVE))
    {
      logmsg("-- Storing IDE bus traffic to sniff.dat");
      if (g_sniffer_mode == SNIFFER_PASSIVE) logmsg("-- Normal IDE bus operation is disabled by passive sniffer mode");
    }
    else
    {
      logmsg("-- Failed to initialize IDE bus sniffer");
      g_sniffer_mode = SNIFFER_OFF;
    }
#else
    logmsg("-- This platform does not support IDE bus sniffer");
    g_sniffer_mode = SNIFFER_OFF;
#endif
  }

  if (ini_getbool("IDE", "disable_status_led", false, CONFIGFILE))
  {
      dbgmsg("-- Disabling status LED");
      platform_disable_led();
  }

  g_ide_activity.set_output_interval_ms(ini_getl("IDE", "throughput_output_ms", IDEActivity::DEFAULT_OUTPUT_UPDATE_MS, CONFIGFILE));

  uint8_t eject_button = ini_getl("IDE", "eject_button", 1, CONFIGFILE);
  platform_init_eject_button(eject_button);
}

static void zuluide_setup_sd_card()
{
    g_sdcard_present = mountSDCard();
    if(!g_sdcard_present)
    {
        g_StatusController.SetIsCardPresent(false);
        blinkStatus(BLINK_ERROR_NO_SD_CARD);
    }
    else
    {
        g_StatusController.SetIsCardPresent(true);
        if (SD.clusterCount() == 0)
        {
            logmsg("SD card without filesystem!");
        }

        print_sd_info();

        if (g_sdcard_present)
        {
            init_logfile();
        }

        check_for_unused_update_files();
        firmware_update();
        searchAndCreateImage((uint8_t*) g_ide_buffer, sizeof(g_ide_buffer));
    }
}


void zuluide_init(void)
{
  platform_init();
  platform_late_init();
  USB.begin();
  Serial.begin(115200);
  zuluide_setup_sd_card();
  zuluide_reload_config();


#ifdef PLATFORM_MASS_STORAGE
  static bool check_mass_storage = true;
  if (check_mass_storage)
  {
    check_mass_storage = false;
    bool rebooted_standard = platform_rebooted_standard();
    bool forced_msc = platform_rebooted_into_msc();
    // The request is only for this boot. Without clearing it, exiting MSC mode and then
    // any reset other than power-on (watchdog, debugger) would enter MSC mode again.
    platform_clear_reboot_request();
    if (!rebooted_standard)
    {
      if (forced_msc || ini_getbool("IDE", "enable_usb_mass_storage", false, CONFIGFILE))
      {
        // Enter MSC mode if forced by menu reboot or USB host is detected.
        if (forced_msc || platform_sense_msc())
        {
          zuluide_msc_loop();
          logmsg("Re-processing filenames and zuluide.ini config parameters");
          zuluide_setup_sd_card();
        }
      }
    }
  }
#endif

  // The image files for dual-device configuration should be able to share the same
  // transfer buffer because only one device can have transfer active at a time.
  g_ide_imagefile = IDEImageFile((uint8_t*)g_ide_buffer, sizeof(g_ide_buffer));

#ifdef ENABLE_DUAL_DEVICE
  g_ide_imagefile2 = IDEImageFile((uint8_t*)g_ide_buffer, sizeof(g_ide_buffer));
#endif

  // Setup the status controller.
  setupStatusController();

  if (!g_ide_device->is_medium_present())
  {
    // Set to ejected state if there is no media present
    g_ide_device->eject_media();
  }

#ifdef STARTUPSOUND
  if (g_sdcard_present && SD.exists(STARTUPSOUND))
  {
    logmsg("Playing " STARTUPSOUND);
    audio_play_wav(STARTUPSOUND);
  }
#endif

  blinkStatus(BLINK_STATUS_OK);
  logmsg("Initialization complete!");
}

void zuluide_main_loop(void)
{
    static uint32_t sd_card_check_time;
    static uint32_t splash_check_time;
    static bool splash_over = false;
    static bool first_loop = true;

    if (first_loop)
    {
        // Give time for basic initialization to run
        // before checking SD card
        sd_card_check_time = millis() + 1000;
        splash_check_time = millis();
        first_loop = false;
    }
    platform_reset_watchdog();
    platform_poll(true);
    g_ide_device->eject_button_poll(true);
    blink_poll();

    g_StatusController.ProcessUpdates();
    g_ControllerImageRequestPipe.ProcessUpdates();
    
    // Checks after 3 seconds if we are still on the Splash screen ( for example if there is no SD card)
    if (!splash_over && (uint32_t)(millis() - splash_check_time) > 3000)
    {
      if (g_DisplayController.GetMode() == zuluide::control::Mode::Splash)
      {
        // Need to force a status controller update to move beyond the Splash screen
        g_StatusController.SetFirmwareVersion(std::string(g_log_firmwareversion));
      }
      splash_over = true;
    }

    save_logfile();

    if (g_sniffer_mode != SNIFFER_PASSIVE)
    {
      ide_protocol_poll();

      if (g_ide_device)
      {
        g_ide_device->poll();
      }
      if (g_ide_device2)
      {
        g_ide_device2->poll();
      }
    }

#ifdef PLATFORM_HAS_SNIFFER
    if (g_sniffer_mode != SNIFFER_OFF)
    {
      platform_sniffer_poll();
    }
#endif

    if (g_sdcard_present)
    {
        // Check SD card status for hotplug
        if ((uint32_t)(millis() - sd_card_check_time) > 5000)
        {
            sd_card_check_time = millis();
            if (!poll_sd_card())
            {
                if (!poll_sd_card())
                {
                    g_sdcard_present = false;
                    g_StatusController.SetIsCardPresent(false);
                    logmsg("SD card removed, trying to reinit");
                    g_ide_imagefile.close();
                    g_ide_device->set_image(nullptr);

                    if (g_ide_device->is_removable())
                    {
                        g_ide_device->eject_media();
                    }

#ifdef ENABLE_DUAL_DEVICE
                    if (g_ide_device2)
                    {
                      g_ide_imagefile2.close();
                      g_ide_device2->set_image(nullptr);
                    }
#endif
                }
            }
        }
    }

    if (!g_sdcard_present && (uint32_t)(millis() - sd_card_check_time) > 1000)
    {
        // Try to remount SD card
        g_sdcard_present = mountSDCard();

        if (g_sdcard_present)
        {
            logmsg("SD card reinit succeeded");
            print_sd_info();

            init_logfile();
            zuluide_reload_config();
            searchAndCreateImage((uint8_t*) g_ide_buffer, sizeof(g_ide_buffer));

            g_StatusController.SetIsCardPresent(true);
            bool positions_swapped = false;
#ifdef ENABLE_DUAL_DEVICE
            positions_swapped = reopenDualDriveImages();
#endif
            if (g_ide_device->is_removable() && ini_getbool("IDE", "no_media_on_sd_insert", 0, CONFIGFILE))
            {
                g_ide_device->set_loaded_without_media(true);
                g_loadedFirstImage = false;
                g_ide_device->set_load_first_image_cb(loadFirstImage);
            }

            if (!g_ide_device->is_loaded_without_media())
            {
              loadFirstImage();
              if (positions_swapped && g_ide_device->is_removable() && !g_ide_device->is_medium_present())
              {
                // Moving the devices initialized them again, as at startup a removable
                // device without media must be put into the ejected state.
                g_ide_device->eject_media();
              }
              g_ide_device->sd_card_inserted();
            }
        }
        else
        {
            blinkStatus(BLINK_ERROR_NO_SD_CARD);
        }

        sd_card_check_time = millis();
    }
}

// -----------------------------------------------------------------------
// USB serial console bridge functions
// Declared extern in ZuluIDE_usb_console.cpp; implemented here because they
// need access to the file-scope statics (g_ide_cdrom, etc.).
// All image load/eject operations go through the ZuluControl StatusController
// so the IDE device, display, and I2C server all see consistent state.
// -----------------------------------------------------------------------

// Helper: map a device index to the IDEDevice pointer
static IDEDevice *console_get_dev(int idx)
{
    if (idx == 0) return g_ide_device;
#ifdef ENABLE_DUAL_DEVICE
    if (idx == 1) return g_ide_device2;
#endif
    return nullptr;
}

// Helper: map a device index to the IDEImageFile pointer
static IDEImageFile *console_get_imgfile(int idx)
{
    if (idx == 0) return &g_ide_imagefile;
#ifdef ENABLE_DUAL_DEVICE
    if (idx == 1) return &g_ide_imagefile2;
#endif
    return nullptr;
}

int zuluide_console_device_count()
{
    int n = (g_ide_device != nullptr) ? 1 : 0;
#ifdef ENABLE_DUAL_DEVICE
    if (g_ide_device2) n++;
#endif
    return n;
}

// Drive type of the device, for listing only the images it can use
drive_type_t zuluide_console_drive_type(int idx)
{
    if (idx == 0) return g_ide_imagefile.get_drive_type();
#ifdef ENABLE_DUAL_DEVICE
    if (idx == 1 && g_ide_device2) return DRIVE_TYPE_RIGID;
#endif
    return DRIVE_TYPE_UKNOWN;
}

const char *zuluide_console_device_type_name(int idx)
{
    IDEDevice *dev = console_get_dev(idx);
    if (!dev)                              return "None";
    if (dev == static_cast<IDEDevice *>(&g_ide_cdrom))     return "CD-ROM";
    if (dev == static_cast<IDEDevice *>(&g_ide_zipdrive))  return "ZIP Drive";
    if (dev == static_cast<IDEDevice *>(&g_ide_removable)) return "Removable";
    return "Hard Drive";
}

bool zuluide_console_is_removable(int idx)
{
    IDEDevice *dev = console_get_dev(idx);
    return dev && dev->is_removable();
}

// Returns the filename of the currently loaded image via the ZuluControl
// StatusController for the primary device, or from the imagefile directly
// for the secondary device.
bool zuluide_console_get_image(int idx, char *buf, size_t buflen)
{
    if (idx == 0)
    {
        const auto &st = g_StatusController.GetStatus();
        if (!st.HasLoadedImage()) return false;
        strncpy(buf, st.GetLoadedImage().GetFilename().c_str(), buflen - 1);
        buf[buflen - 1] = '\0';
        return buf[0] != '\0';
    }
#ifdef ENABLE_DUAL_DEVICE
    if (idx == 1)
    {
        IDEImageFile *f = console_get_imgfile(1);
        return f && f->is_open() && f->get_filename(buf, buflen);
    }
#endif
    return false;
}

// Load an image by full SD-card path, going through ZuluControl for the
// primary device so observers (display, I2C) see the state change.
void zuluide_console_load_image(int idx, const char *path)
{
    if (!path || path[0] == '\0') return;

    if (idx == 0)
    {
        g_StatusController.LoadImage(zuluide::images::Image(std::string(path)));
        return;
    }
#ifdef ENABLE_DUAL_DEVICE
    if (idx == 1)
    {
        IDEDevice    *dev = console_get_dev(1);
        IDEImageFile *f   = console_get_imgfile(1);
        if (!dev || !f) return;
        f->close();
        f->open_file(path, false);
        if (f->is_open())
            dev->insert_media(f);
    }
#endif
}

// Eject via ZuluControl for the primary device (triggers status_observer →
// button_eject_media), direct call for the secondary device.
void zuluide_console_eject(int idx)
{
    if (idx == 0)
    {
        g_StatusController.EjectImage();
        return;
    }
#ifdef ENABLE_DUAL_DEVICE
    if (idx == 1)
    {
        IDEDevice *dev = console_get_dev(1);
        if (dev) dev->button_eject_media();
    }
#endif
}

// Re-insert the image that is currently open in the imagefile.
// For the primary device this reloads through ZuluControl so all observers
// see the state change.
bool zuluide_console_insert(int idx)
{
    if (idx == 0)
    {
        char path[MAX_FILE_PATH];
        if (!g_ide_imagefile.is_open() ||
            !g_ide_imagefile.get_filename(path, sizeof(path)) ||
            path[0] == '\0')
            return false;
        g_StatusController.LoadImage(zuluide::images::Image(std::string(path)));
        return true;
    }
#ifdef ENABLE_DUAL_DEVICE
    if (idx == 1)
    {
        IDEDevice    *dev = console_get_dev(1);
        IDEImageFile *f   = console_get_imgfile(1);
        if (!dev || !f || !f->is_open()) return false;
        dev->insert_media(f);
        return true;
    }
#endif
    return false;
}

// Advance to the next image in the alphabetical sequence, wrapping from the
// last image back to the first.
//
// IDEDevice::insert_next_media() is guarded by m_removable.ejected so it
// returns false whenever media is currently inserted — useless from the
// console.  We replicate the same ImageIterator logic here but without that
// guard, and route the load through g_StatusController so all ZuluControl
// observers (display, I2C server, status_observer → load_image) see the
// change.
bool zuluide_console_load_next(int idx)
{
    if (idx != 0)
    {
        // Secondary device: fall through to the device's own implementation.
        IDEDevice *dev = console_get_dev(idx);
        return dev && dev->insert_next_media();
    }

    zuluide::images::ImageIterator iter;
    iter.SetDriveTypeFilter(zuluide_console_drive_type(0));
    iter.Reset();
    if (iter.IsEmpty())
    {
        iter.Cleanup();
        return false;
    }

    // Position the iterator at the currently loaded image so IsLast() is
    // accurate.  After Reset(), root is open so MoveToFile / MoveFirst both
    // work correctly for root-directory images.
    bool positioned = false;
    const auto &st = g_StatusController.GetStatus();
    if (st.HasLoadedImage())
    {
        const char *cur = st.GetLoadedImage().GetFilename().c_str();
        positioned = iter.MoveToFile(cur);
    }

    bool moved = false;
    if (positioned)
    {
        // Wrap last → first, otherwise step forward one image.
        moved = iter.IsLast() ? iter.MoveFirst() : iter.MoveNext();
    }
    else
    {
        // No current image or current not found — go to the first image.
        moved = iter.MoveFirst();
    }

    if (!moved)
    {
        iter.Cleanup();
        return false;
    }

    auto img = iter.Get();
    iter.Cleanup();

    if (img.GetFilename().empty())
        return false;

    g_StatusController.LoadImage(img);
    return true;
}
