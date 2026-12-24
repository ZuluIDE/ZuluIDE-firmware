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

#include "status_widget.h"
#include "ZuluIDE_log.h"

static std::string makeImageSizeStr(uint64_t size);

using namespace zuluide;

// Two hard drive layout: a "0:" / "1:" label followed by the image name, one row per device.
static const char* const DEVICE_LABEL[2] = {"0:", "1:"};
static const uint16_t DEVICE_ROW_Y[2] = {4, 20};
static const uint16_t DEVICE_LABEL_WIDTH = 12;
static const uint16_t DEVICE_ROW_HEIGHT = 8;

StatusWidget::StatusWidget(Adafruit_SSD1306 *g, Rectangle b, Size cb) :
  Widget(g, b),
  imagename {g, b.MakeCentered({b.size.width, cb.height})},
  deferred_load {g, b.MakeCenteredAt(24, {b.size.width, cb.height})},
  device_imagename {
    {g, {{(uint16_t)(b.topLeft.x + DEVICE_LABEL_WIDTH), (uint16_t)(b.topLeft.y + DEVICE_ROW_Y[0])},
         {(uint16_t)(b.size.width - DEVICE_LABEL_WIDTH), DEVICE_ROW_HEIGHT}}},
    {g, {{(uint16_t)(b.topLeft.x + DEVICE_LABEL_WIDTH), (uint16_t)(b.topLeft.y + DEVICE_ROW_Y[1])},
         {(uint16_t)(b.size.width - DEVICE_LABEL_WIDTH), DEVICE_ROW_HEIGHT}}}
  }
{
  charBounds = cb;
}

const uint8_t* StatusWidget::deviceIcon(bool loaded) {
  switch (currentSysStatus->GetDeviceType()) {
    case drive_type_t::DRIVE_TYPE_ZIP100:
    case drive_type_t::DRIVE_TYPE_ZIP250:
      return loaded ? zipdrive_loaded : zipdrive_empty;
    case drive_type_t::DRIVE_TYPE_RIGID:
      return loaded ? harddrive_loaded : harddrive_empty;
    default:
      return loaded ? cdrom_loaded : cdrom_empty;
  }
}

bool StatusWidget::showsTwoHardDrives(const zuluide::status::SystemStatus &status) {
  return status.HasTwoHardDrives();
}

void StatusWidget::Update (const zuluide::status::SystemStatus& status) {
  if (!currentSysStatus || !currentSysStatus->LoadedImagesAreEqual(status)) {
    const char* filename = status.HasLoadedImage() ? status.GetLoadedImage().GetFilename().c_str() : "";
    imagename.SetToDisplay(filename);

    const char* message = status.IsDeferred() ? "To load image, eject device from host system" : "";
    deferred_load.SetToDisplay(message);
  }

  if (showsTwoHardDrives(status)) {
    // The main device is device 0 when it is the primary device, otherwise the second device is.
    const char* missing = status.IsCardPresent() ? "[NO IMAGE]" : "[NO SD CARD]";
    std::string main = status.HasLoadedImage() ? status.GetLoadedImage().GetFilename() : missing;
    std::string second = status.HasSecondDeviceImage() ? status.GetSecondDeviceImage().GetFilename() : missing;
    std::string filename[2] = {
      status.IsPrimary() ? main : second,
      status.IsPrimary() ? second : main
    };

    for (int i = 0; i < 2; i++) {
      // Only reset the scrolling when the name changes.
      if (filename[i] != device_filename[i]) {
        device_filename[i] = filename[i];
        device_imagename[i].SetToDisplay(device_filename[i].c_str());
      }
    }
  }

  Widget::Update(status);
}

void StatusWidget::Update (const zuluide::control::DisplayState &disp) {
  imagename.Reset();
  deferred_load.Reset();
  device_imagename[0].Reset();
  device_imagename[1].Reset();
  Widget::Update(disp);
}

bool StatusWidget::Refresh () {
  if (currentSysStatus && showsTwoHardDrives(*currentSysStatus)) {
    bool update = device_imagename[0].CheckAndUpdateScrolling(get_absolute_time());
    update = device_imagename[1].CheckAndUpdateScrolling(get_absolute_time()) || update;
    return update;
  }

  bool update = imagename.CheckAndUpdateScrolling(get_absolute_time());
  update = deferred_load.CheckAndUpdateScrolling(get_absolute_time()) || update;
  return update;
}

void StatusWidget::displayTwoHardDrives() {
  for (int i = 0; i < 2; i++) {
    device_imagename[i].Display();

    // Draw the label after the name, its background covers the part of a scrolling
    // name that has moved left of the name's bounds.
    graph->setCursor(bounds.topLeft.x, bounds.topLeft.y + DEVICE_ROW_Y[i]);
    graph->print(DEVICE_LABEL[i]);
  }
}

void StatusWidget::Display () {
  graph->setTextColor(WHITE, BLACK);

  if (!currentSysStatus) {
    logmsg("currentSysStatus is null in the StatusWidget");
    return;
  }

  if (showsTwoHardDrives(*currentSysStatus)) {
    displayTwoHardDrives();
    return;
  }

  if (currentSysStatus->HasLoadedImage()) {
    imagename.Display();
    deferred_load.Display();

    auto size = currentSysStatus->GetLoadedImage().GetFileSizeBytes();
    if (size != 0) {
      auto sizeStr = makeImageSizeStr(size);
      auto toShow = sizeStr.c_str();
      DrawCenteredTextAt (toShow, 0);
    }

    // Draw the icon.
    graph->drawBitmap(0, 0, deviceIcon(true), 18, 9, WHITE);

  } else if (!currentSysStatus->IsCardPresent()) {
    graph->drawBitmap(0, 0, deviceIcon(false), 18, 9, WHITE);

    DrawCenteredText("[NO SD CARD]");
  } else {
    graph->drawBitmap(0, 0, deviceIcon(false), 18, 9, WHITE);

    DrawCenteredText("[NO IMAGE]");
  }

  // Display primary/secondary
  const char* text = currentSysStatus->IsPrimary() ? "pri" : "sec";
  auto textSize = MeasureText(text);
  graph->setCursor(bounds.Right() - textSize.width, 0);
  graph->print(text);
}

static void truncate(std::string& toProcess) {
  auto idx = toProcess.find('.');
  if (idx != std::string::npos && idx + 2 < toProcess.length()) {
    toProcess.erase(idx+2);
  }
}

static std::string makeImageSizeStr(uint64_t size) {
  if (size > 1073741824) {
    auto sizeStr = std::to_string(size / 1073741824.0d);
    truncate(sizeStr);
    sizeStr += " GB";
    return sizeStr;
  } else if (size > 1048576) {
    auto sizeStr = std::to_string(size / 1048576.0d);
    truncate(sizeStr);
    sizeStr += " MB";
    return sizeStr;
  } else {
    auto sizeStr = std::to_string(size);
    truncate(sizeStr);
    sizeStr += " B";
    return sizeStr;
  }
}
