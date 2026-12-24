# RADE V2 receive - the speed test

RADE is FreeDV's neural voice mode. This firmware does not have it as a mode yet: it carries a **speed test** that answers whether the
receiver fits the CPU and its memory. MENU > System > page 3 > **RADE speed test** (or `rade start` on the console). It decodes a stored
signal; nothing is received or transmitted. A decoder (DIGI, FreeDV, DATV) that is started, or PTT, ends it. About 20 s.

| Row | Meaning |
|---|---|
| RADE CPU load | the CPU time of demodulator + decoder + voice over the length of the signal (the better of passes A and B); max = the longest decoder call |
| RADE parts | the same, split: demodulator + decoder + voice (FARGAN) |
| RADE memory | read speed of the weights without / with cache preloading; cycles per instruction over the whole test |
| RADE voice | `right` = the voice is bit for bit the reference; gaps = for how long the speaker ran dry in the real-time pass |

The log (`log`, console) has every stage of every pass: load, calls, longest call, cycles, instructions, L1 misses.

- `main/firmware/fdv/rade.c` the test; `main/modules/rade` the module RADE (code, 68 KB of RAM); `main/rade` the vendored sources (its README).
- The weights (1.65 MB) do not fit the module arena: they are the data pack RADEW (`main/modules/DATA`, `mod_data_step()`), unpacked into
  the decoder arena, followed by the signal (RADESIG, 5 s, real, 8 kS/s) and the decoder's state.
- Estimates before the radio (2 cycles per instruction, no memory model): see `emu/fw/test_fw_rade.py`.
- `RADE_CRC` in rade.c is the voice's CRC-32 of the emulator run, whose output was compared with ezDV's own code on a PC. Any change to the
  module's code or flags changes it.
- The signal: `wav/brian_g8sez.wav` of github.com/drowe67/radae (BSD 2-Clause), modulated on a PC with ezDV's RADE V2 transmitter.

In the emulator (2 cycles per instruction, no memory model; a radio has not run it yet): 42-44 % of the CPU = demodulator 13 % + decoder 10-12 % +
voice 19-20 %, no gaps in the real-time pass. What the memory adds is what the test is for.

Size: the weights and the signal make the firmware-main package 1.5 MB larger (4,182,474 bytes). The installer takes parts of at most 4 MiB
(`PKG_PART_MAX`, 11,830 bytes left) and has no RAM to decompress one this large, so `tools/mkrelease.py` stores it uncompressed.
