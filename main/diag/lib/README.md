# main/diag/lib - the diagnostics' own variants of two service-image files

The diagnostic firmware reuses the bootloader's sources (`main/bootloader/core/`, `main/probes/`) unchanged wherever it can.
Two files exist here in the variant the diagnostics were written against, because the bootloader's
current versions do not fit and the bootloader's sources are never edited for this image (any change
under `main/bootloader/core/` changes the bootloader's build id and so its binary):

| File | Bootloader's file | Why a variant |
|---|---|---|
| `svc.h` | `main/bootloader/core/svc.h` | The bootloader 0.2 header declares its own interfaces (firmware-main, menu, display, `log_close(void)` ...); `log_close` collides with a function of `m_gps.c`, and the diagnostics use none of it. This is the earlier, smaller header. |
| `usb0.c` | `main/bootloader/core/usb/usb0.c` | USB descriptor strings: the diagnostics announce themselves as "IC-705 service monitor (SVC)" / "SVC705", the bootloader as "IC-705 bootloader console" / "O705BL". The bootloader's file also has `con_shutdown()`, which this image does not use. Otherwise identical code. |

Everything else is shared: `main/bootloader/core/{util,sha256,sdhi,diskio}.c`, `main/bootloader/core/fatfs/`, `main/bootloader/core/{hw,fsg}.h`,
`main/bootloader/core/include/`, `main/bootloader/core/usb/usb0.h`, `main/probes/common`, `main/probes/panel`, `main/probes/dsp_common`,
`main/probes/audio_common`, `main/probes/dsp_boot`. Their differences to the diagnostics' former fork (comments,
functions this image does not link) leave the image byte-identical; proof build in `../../build_diag.sh`.

`main/bootloader/core/*.c` compiled into this image see `main/bootloader/core/svc.h` (a quoted include finds the file next to the
source first); the diag and probe sources see `lib/svc.h` (`-Ilib` precedes `-I../bootloader/core`).
