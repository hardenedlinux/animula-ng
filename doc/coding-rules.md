<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Coding rules for core/

For formal verification, from the first line:
- no function pointers (dispatch with `switch`, or the computed-goto table
  that `AN_DISPATCH_SWITCH` turns back into a switch)
- no recursion; every loop has an explicit bound (`loop variant` comments
  mark it)
- no unions for type punning (`an_memcpy` for float bits), no VLAs
- pointer arithmetic only on checked indices
- fixed-width integers; mutable state only in the caller's `an_vm` /
  `an_prog`; file-scope data is `const`
- no signed overflow; `-fno-strict-overflow -fno-strict-aliasing` on every
  layer; `-Wall -Wextra -Werror -Wconversion -Wsign-conversion
  -Wmissing-prototypes`
- core includes only `vos/vos.h`; nothing OS-specific above VOS
- no abort: every failure is an `an_status`
- kernel builds: no float, no display/IO, no higher-order primitives, stack
  frames under 1 KiB
