# Copyright (c) 2027 HardenedLinux Animula
# Author: Nala Ginrut <roy@hardenedlinux.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

board_runner_args(dfu-util "--pid=1eaf:0003" "--alt=2")

include(${ZEPHYR_BASE}/boards/common/dfu-util.board.cmake)
include(${ZEPHYR_BASE}/boards/common/openocd.board.cmake)
