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

#include <zuluide/control/display_state.h>

using namespace zuluide::control;

MenuState::MenuState (MenuState::Entry value, bool hardDrive) :
  currentEntry(value),
  hardDriveMenu(hardDrive) {
  if (!IsEntryShown(currentEntry)) {
    currentEntry = Entry::Info;
  }
}

MenuState::MenuState (const MenuState &src) : currentEntry(src.currentEntry), hardDriveMenu(src.hardDriveMenu) { }

MenuState::Entry MenuState::GetCurrentEntry () const {
  return currentEntry;
}

bool MenuState::IsHardDriveMenu () const {
  return hardDriveMenu;
}

bool MenuState::IsEntryShown (MenuState::Entry entry) const {
  return !(hardDriveMenu && (entry == Entry::Eject || entry == Entry::Select));
}

MenuState& MenuState::operator=(const MenuState& src) {
  currentEntry = src.currentEntry;
  hardDriveMenu = src.hardDriveMenu;
  return *this;
}

void MenuState::MoveToNextEntry() {
  moveToEntry(true);
}

void MenuState::MoveToPreviousEntry() {
  moveToEntry(false);
}

void MenuState::moveToEntry(bool next) {
  // Step over the entries that are not shown, there are only four entries.
  for (int i = 0; i < 4; i++) {
    if (next) {
      switch (currentEntry) {
      case Entry::Eject: currentEntry = Entry::Back; break;
      case Entry::Select: currentEntry = Entry::Eject; break;
      case Entry::Info: currentEntry = Entry::Select; break;
      case Entry::Back: currentEntry = Entry::Info; break;
      }
    } else {
      switch (currentEntry) {
      case Entry::Eject: currentEntry = Entry::Select; break;
      case Entry::Select: currentEntry = Entry::Info; break;
      case Entry::Info: currentEntry = Entry::Back; break;
      case Entry::Back: currentEntry = Entry::Eject; break;
      }
    }

    if (IsEntryShown(currentEntry)) {
      return;
    }
  }
}
