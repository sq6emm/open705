> **Partly OBSOLETE (2026-12-06):** written for the earlier service image; the split into a "core" and a USB/monitor work package and the slot rules are history; the monitor / GDB command descriptions are still valid. Current description: docs/BOOTLOADER.md.

# Integration notes (core <-> USB/monitor)

Ownership: `main/bootloader/core/usb/`, `main/bootloader/core/mon/`, `emu/usbmodel/`, `tools/gdbtool/` belong to the USB/monitor
side; everything else to the core side. The contract is `main/bootloader/core/include/con.h` (+ `plat.h`).

Build: `main/bootloader/core/Makefile` compiles every `*.c` / `*.S` in `main/bootloader/core/`, `main/bootloader/core/usb/`, `main/bootloader/core/mon/` and
`main/bootloader/core/fatfs/` with `-I main/bootloader/core/include -I svc`. Until the USB side lands, `main/bootloader/core/stubs_con.c` provides weak
`con_*` / `mon_*` implementations; strong definitions replace them automatically.
`scripts/build.sh` (repo root) runs the build + tests in Docker on the remote host.

Boot order (`main/bootloader/core/main.c`): plat/LED -> SD + FAT + log (never fatal) -> flash probe (never fatal) ->
`con_init()` (never fatal) -> `\SVC\CMD.TXT` -> `for (;;) { bg_poll(); mon_poll(); }`
(`bg_poll()` calls `con_poll()`).

Core commands are registered with `mon_register()` before the loop starts: `info log token sd
flash restore restoredat dump boot reboot reset selfupdate`. They print through `con_write()`.

Emulator: `emu/svcemu.py` (Unicorn). A peripheral model is a Python object registered with
`Machine.add_mmio(base, size, read_fn(addr, size) -> int, write_fn(addr, size, value))`
(addresses are absolute). `emu/usbmodel/__init__.py`, if present, must expose
`attach(machine) -> model`; the harness calls it at start-up. Exceptions are not delivered by
Unicorn itself: the harness injects undef / svc / bkpt / data-abort / prefetch-abort entries
(mode switch, SPSR, LR, VBAR vector, DFSR/DFAR) so the image's own handlers run. Time: the
harness hooks `ccnt_ret` and returns a virtual 384 MHz cycle count (`Machine.cycles`).
`Machine.run(until=callable, max_seconds=...)` runs until the callable returns true; it can be
called repeatedly (state is kept), so a host-side script can pump the machine.

> **Decoders (20261218):** the integration of the decoders is main/digi/INTEGRATION.md; the own stream decoders of the product
> firmware (RTTY, NAVTEX, ACARS, PSK, SSTV, WEFAX), the continuous-decoder pattern and the picture view are its section 7a.
