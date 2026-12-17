# Screenshot over the console (`m_shot.c`, `tools/screenshot705.py`)

**Emulation only (Unicorn rig). Not run on the shared QEMU machine, never on a radio.**

Purpose: on the radio only the USB console is visible from the PC. `screenshot` fetches exactly the picture the
firmware has drawn - the frame buffer the LCD controller scans out - so it can be compared with what is seen on
the panel.

    screenshot info        scan-out configuration read back from the LCD controller's registers
    screenshot usb         the picture as a BMP over this console (no card needed)
    screenshot             the same BMP to the SD card: \OPEN705\SHOT0001.BMP, SHOT0002.BMP ... (first free number)
    screenshot <file>      to that file (no directory given: \OPEN705\<file>; an existing file is replaced)
    shot ...               alias

## What is read

- The registers of VDC5 channel 0 at the moment of the command, not the firmware's own variables: for the four
  graphics planes (GR0 0xFCFF7600, GR1 0xFCFF7D00, GR2 0xFCFF7700, GR3 0xFCFF7780) frame read enable (FLM_RD bit
  0), base address (FLM2), stride (FLM3), lines (FLM5), width / pixel format / read swap (FLM6), display select
  (AB1), window (AB2, AB3); the panel clock enable (0xFCFF7A98 bit 8); STBCR9 bit 1 (VDC5 clock).
- A plane counts as shown when frame read is on and display select is 2 or 3 (the rule of the QEMU machine's
  VDC5 model). The screenshot reads the **topmost shown plane**. This firmware shows one plane (GR2, RGB565,
  480 x 272, stride 960, base 0x20900000). If several planes were shown, only the topmost is read - the planes
  are not mixed - and the command says so.
- Supported: RGB565 (format 0) with read swap 6 (16-bit little-endian words, as this CPU stores them), up to
  1024 x 1024, frame buffer inside RAM (0x20000000..0x209FFFFF). Anything else is refused with the reason;
  `screenshot info` still prints the registers.
- The registers are read back as programmed. On the real controller a value takes effect at the next register
  update / vertical sync; the firmware programs the plane once at start, so the two are the same here.
- Only read accesses. Nothing of the display, the controller or the frame buffer is written.
- The picture is not frozen while it is read (about 0.3 s for the file, the transfer time for USB). Nothing
  draws inside the command (drawing happens in the main loop), so the picture is consistent.
- Backlight and panel are not part of it: a dark backlight still gives the full picture.

## File format

Uncompressed 24-bit BMP, 54-byte header, bottom-up, rows padded to 4 bytes: 480 x 272 = 391 734 bytes.
5-bit and 6-bit channels are scaled to 8 bits as `v * 255 / 31` and `v * 255 / 63` (white = 255; the same
scaling as the QEMU machine's frame.png and the rig's rendering).

The command ends with one line:

    screenshot: 480 x 272 from GR2, frame buffer 20900000 RGB565 stride 960 -> USB console, BMP 24 bit 391734 bytes, pixel data crc32 xxxxxxxx

`pixel data crc32` is the CRC-32 (zlib) of the file from byte 54 on.

## `screenshot usb`

    SHOT-BEGIN bmp 391734 480 272
    <base64, 76 characters per line: 57 bytes of the file>
    SHOT-END 391734 <crc32 of the whole file, 8 hex digits>

`SHOT-ABORT` instead of `SHOT-END` when the transfer was stopped (Ctrl-C, or the console took nothing for 5 s).
The lines go through the console queue with flow control (the command waits while more than 16 KiB are
queued), not into the RAM log or `\OPEN705\LOG.TXT`. About 530 kB of text. The firmware has no binary transfer
protocol of its own (the bootloader's `sd get` framing is not part of this image), hence base64 with length and
CRC. A connected Bluetooth or TCP console receives a copy of the lines and may lose some: take screenshots over
USB.

PC side (`tools/screenshot705.py`, standard library only for TCP, pyserial for a serial device):

    python3 tools/screenshot705.py -p /dev/ttyACM0 -o shot          # radio
    python3 tools/screenshot705.py -p 127.0.0.1:50705 -o shot       # QEMU machine, USB (A) relay
    ... --info                                                       # print `screenshot info` first

It sends `screenshot usb`, checks length and CRC-32 (three attempts), writes `shot.bmp` (the file as sent) and
`shot.png` (same pixels).

## SD card form and the receiver

This image never uses the SD card while the switched rails are on (an SD transfer can take longer than the
watchdog period that guards them). With the receiver or an audio session running `screenshot [<file>]` is
therefore refused (`... use screenshot usb`); `screenshot usb` works in every state. Between two picture lines
the command runs the background poll (console, audio stream pump, watchdog), so reception audio keeps running.

## Tests

`emu/diag/test_m_shot.py` (suite `diag-m_shot`): `usb` (boot page, `run lcd` page, a ramp with every 5/6/5 level:
equal to the rig's rendering pixel for pixel; alias; length / CRC; no controller register written; PNG of the
tool), `info` (register values; another base programmed -> the picture follows; plane off, other format, base
outside RAM, bad stride -> refused), `file` (automatic names, given name, directory; identical to the USB stream;
no card -> refused, USB still works), `audio` (LCD page AUDIO running: picture correct, no missed set / stall in
the DMA stream; file form refused).

## Not verified

- Real hardware and the QEMU machine (their VDC5 register read-back; the QEMU model mixes planes, this command
  does not).
- Throughput and loss on a real USB CDC link (the CRC catches a damaged transfer; the tool repeats).
- Windows serial port names in the tool (`COMn` is passed to pyserial, untested).
