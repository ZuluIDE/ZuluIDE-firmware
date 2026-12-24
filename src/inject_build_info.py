# ZuluIDE(TM) - Copyright (c) 2026 Rabbit Hole Computing(TM)
#
# ZuluIDE(TM) firmware is licensed under the GPL version 3 or any later version.
#
# https://www.gnu.org/licenses/gpl-3.0.html
# ----
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# Under Section 7 of GPL version 3, you are granted additional
# permissions described in the ZuluIDE Hardware Support Library Exception
# (GPL-3.0_HSL_Exception.md), as published by Rabbit Hole Computing(TM).
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

# PlatformIO extra script that records which commit and when the firmware was built.
#
# __DATE__ and __TIME__ only change when the file using them is recompiled, so the
# boot log can show an old build time for new firmware. On every build this script
# writes src/ZuluIDE_build_info_generated.h (not in git) with:
#   ZULU_BUILD_GIT_REV    short commit hash, with "-dirty" when tracked files are modified
#   ZULU_BUILD_TIMESTAMP  local build time as YYYY-MM-DDTHH:MM:SS
# ZuluIDE_log.cpp includes the header, so it is recompiled whenever the header changes.
#
# A header is used instead of compiler defines because the script runs while SCons
# reads the build scripts, after the compile commands of the sources may already have
# been created, but always before the compiler runs.

import datetime
import os
import subprocess

Import("env")

HEADER_NAME = "ZuluIDE_build_info_generated.h"


def run_git(project_dir, args):
    result = subprocess.run(["git"] + args, cwd=project_dir,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            universal_newlines=True)
    if result.returncode != 0:
        raise RuntimeError("git " + " ".join(args) + " failed: " + result.stderr.strip())
    return result.stdout.strip()


def git_revision(project_dir):
    try:
        revision = run_git(project_dir, ["rev-parse", "--short", "HEAD"])
        changes = run_git(project_dir, ["status", "--porcelain", "--untracked-files=no"])
    except (OSError, RuntimeError) as error:
        # Still build, but make it visible that the revision is missing.
        print("inject_build_info.py: WARNING: no git revision, using \"unknown\": " + str(error))
        return "unknown"
    if changes:
        revision += "-dirty"
    return revision


def c_string(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def write_header(path, revision, timestamp):
    content = ("// Written by src/inject_build_info.py on every build, do not edit or commit.\n"
               "#pragma once\n"
               "#define ZULU_BUILD_GIT_REV " + c_string(revision) + "\n"
               "#define ZULU_BUILD_TIMESTAMP " + c_string(timestamp) + "\n")

    if os.path.exists(path):
        with open(path, "r") as existing:
            if existing.read() == content:
                return

    # Write next to the header and rename, so the compiler never reads a partial file.
    temp_path = path + ".tmp"
    with open(temp_path, "w", newline="\n") as header:
        header.write(content)
    os.replace(temp_path, path)


project_dir = env.subst("$PROJECT_DIR")
header_path = os.path.join(env.subst("$PROJECT_SRC_DIR"), HEADER_NAME)
build_revision = git_revision(project_dir)
build_timestamp = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")

# A failure to write the header stops the build with the exception.
write_header(header_path, build_revision, build_timestamp)
print("inject_build_info.py: git " + build_revision + ", built " + build_timestamp)
