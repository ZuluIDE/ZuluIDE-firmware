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

#include "control_interface.h"
#include "ZuluIDE_log.h"
#include "eject_controller.h"
#include "menu_controller.h"
#include "select_controller.h"
#include "status_controller.h"

using namespace zuluide::control;

void ControlInterface::SetDisplayController(StdDisplayController* dispController) {
  displayController = dispController;
  displayController->AddObserver([&](auto cur) { handleDisplayStateUpdate(cur); });
}

void ControlInterface::RotaryUpdate(int offset) {
  switch(currentDisplayMode) {
  case Mode::Eject: {
    displayController->GetEjectController().MoveToNextEntry();
    break;
  }
    
  case Mode::Status: {
    int cur = offset;
    while (cur > 0) {
      displayController->GetStatusController().DecreaseImageNameOffset();
      cur--;
    }
    
    while (cur < 0) {
      displayController->GetStatusController().IncrementImageNameOffset();
      cur++;
    }
    
    break;
  }

  case Mode::Menu: {
    int cur = offset;
    while (cur > 0) {
      displayController->GetMenuController().MoveToNextEntry();
      cur--;
    }
    
    while (cur < 0) {
      displayController->GetMenuController().MoveToPreviousEntry();
      cur++;
    }
    
    break;
  }

  case Mode::Select: {
    int cur = offset;
    displayController->GetSelectController().ResetImageNameOffset();
    while (cur > 0) {
      displayController->GetSelectController().GetNextImageEntry();
      cur--;
    }
    
    while (cur < 0) {
      displayController->GetSelectController().GetPreviousImageEntry();
      cur++;
    }
    
    break;
  }

  case Mode::Info: {
    int cur = offset;
    while (cur > 0) {
      displayController->GetInfoController().DecreaseFirmwareOffset();
      cur--;
    }
    
    while (cur < 0) {
      displayController->GetInfoController().IncrementFirmwareOffset();
      cur++;
    }
    
    break;
  }

  case Mode::Splash: {
    // Non-interactive screen
    break;
  }
  }
}

void ControlInterface::RotaryButtonPressed() {
  switch(currentDisplayMode) {
  case Mode::Status: {
      displayController->GetStatusController().ChangeToMenu();
    break;
  }

  case Mode::Menu: {
    displayController->GetMenuController().ChangeToSelectedEntry();
    break;
  }

  case Mode::Eject: {
    displayController->GetEjectController().DoSelectedEntry();
    break;
  }

  case Mode::EjectPrevented: {
    displayController->GetEjectPreventedController().GoBack();
    break;
  }

  case Mode::Select: {
    displayController->GetSelectController().SelectImage();
    break;
  }

  case Mode::Info: {
    displayController->SetMode(Mode::Status);
    break;
  }
  }
}

void ControlInterface::PrimaryButtonPressed() {
  switch(currentDisplayMode) {
  case Mode::Select: {
    displayController->GetSelectController().DecreaseImageNameOffset();
    break;
  }
  default:
    break;
  }
}

void ControlInterface::SecondaryButtonPressed() {
  switch(currentDisplayMode) {
  case Mode::Select: {
    displayController->GetSelectController().IncrementImageNameOffset();
    break;
  }

  case Mode::Status: {
    // Hard drive images cannot be ejected.
    if (currentStatus.HasLoadedImage() && !currentStatus.IsHardDriveOnly()) {
      if(statusController && statusController->IsPreventRemovable())
        displayController->SetMode(Mode::EjectPrevented);
      else
        displayController->SetMode(Mode::Eject);
      }
    
    break;
  }
    
  default:
    break;      
  }
}

void ControlInterface::HandleSystemStatusUpdate(const zuluide::status::SystemStatus& current) {
  // Make a copy and move into member.
  currentStatus = std::move(zuluide::status::SystemStatus(current));
}

void ControlInterface::handleDisplayStateUpdate(const DisplayState& current) {
  currentDisplayMode = current.GetCurrentMode();
}
