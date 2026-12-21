# How stock ICOM main firmware (1.40) remembers the operating state

Status: research, 2026-12-21 (RE notes, no ICOM code; copied from `/data/claude/open705-icomstate/` with fw 20261221v87, which
acts on suggestion 2 below: the hot ring of docs/EEPROM_PRODUCT_SETTINGS.md 4.2, block H).

Evidence labels: **[E]** traced in a private emulator instance running stock 1.40 (container `open705-icomstate-emu`,
EEPROM images polled every 50 ms; trace `/data/claude/open705-icomstate/poll_trace.log`). **[C]** read from the
decompile / raw image (`main.application.bin` of 705E140, base 0x20005000). **[S]** service manual page.
**[D]** earlier project notes. **[I]** inference.

## 1. Where the state lives

- Only in the two GT24C1024 EEPROMs on RIIC0 (IC705 / IC706, SM p85, VCC = H3R3V) [S][C]. Nothing goes to the SD card
  unless the user saves settings. No flush caller writes anywhere else [C].
- Backup battery: BT751 ML414H (rechargeable coin cell) feeds only the VBAT pin of the RTC RX8130CE IC751, through
  Q752 / R751 3.3k, charged from H3R3V through D751 / D752 (SM p85) [S]. It does not keep CPU RAM alive.
- CPU RAM survives only while DC or battery is present (stock "off" is deep standby on the hold rails, HW_FACTS) [D].
  After a real supply cut the emulator booted from fresh RAM and restored everything from the EEPROM [E].

## 2. What is kept, and where (logical EEPROM addresses)

| State | Address | Write latency | Evidence |
|---|---|---|---|
| VFO frequency (u32 LE Hz), two places | band slot +0x01 and +0x4F (slot 1: 0x3C981, 0x3C9CF) | 1.3..1.5 s after the last change | E |
| Mode (high nibble) + filter (low nibble) | band slot +0x05 and +0x53 | same | E |
| SPLIT | band slot +0x00 and +0x4E | same | E |
| Slot write counter (u16) | band slot +0x169 | +1 per commit | E, C |
| AF volume (0..255) | 0x3998F (block 2 + 0x6CF) | 0..0.46 s | E |
| NB / NR on-off | 0x37782 / 0x37783 | 0..0.46 s | E |
| AGC (per mode) | 0x378A8 | 0..0.46 s | E |
| P.AMP / ATT (per band) | 0x378B4 | 0..0.46 s | E |
| Twin PBT | 0x37869 | 0..0.46 s | E |
| Filter / mode side tables | 0x37825, 0x3778A, 0x37795 | 0..0.46 s | E |
| Menu settings, band stack, memories | blocks below, memories below 0x355C0 | 0..0.46 s (blocks) | C, D |
| Power state word ("was on" = bit 7) | 0x3FB40 | at every on / off | E |
| Last GPS position, 10 + 11 bytes, 8-bit sums | 0x3FB47, 0x3FB51 | orderly power-off only | E, C |

Blocks scanned by the background saver (table at ROM 0x202DE924: live RAM, shadow RAM, EEPROM, length) [C]:
0x355C0/0x2190, 0x37780/0x90B, 0x392C0/0x1099, 0x3A780/0x14C, 0x3AB80/0x1C7F.
Band-slot ring: 0x3C800 + b * 0x180, b = 0..7, record 0x16B bytes (0x169 data from RAM 0x203EBC2E + u16 counter);
slot index byte at 0x3FC80.

Stock has no MUTE: no "mute" string in the image [C]; volume is the AF byte above. RF gain and SQL were not traced.

## 3. When it writes

Two mechanisms, both run from the main loop `FUN_200d4f00` on every pass (skipped while `FUN_2006533c` is non-zero) [C]:

1. **Block scrubber `FUN_2004e730`**: compares 32 bytes of live RAM against a shadow copy per pass and writes only the
   differing span (`FUN_201270a8` trims both ends). No debounce. A full pass over the 714 chunks takes about 0.46 s [E],
   so a change is in the EEPROM within 0.46 s. While the AF knob turns, the same byte is rewritten about twice a second [E].
2. **Band-slot saver `FUN_200604d0`**: polls every ~100 ms, restarts a timer whenever the 0x169-byte VFO block changed,
   and commits once it has been stable for 13 ticks. Measured 1.2..1.45 s after the last change; six dial steps at 1 s
   spacing produced one commit, 1.43 s after the last [E]. Only changed bytes are written, plus the counter.

Tick base [I from E]: `FUN_20104b0c` cascades T, 2T, 4T, 8T, 20T, 200T; the measured 1.3 s debounce and 0.5 s POWER hold
fit T = 0.5 ms (200T = 100 ms). After each page write the driver blocks that chip for 5 ticks of 4T (about 10 ms).

Orderly power-off (POWER held about 0.5 s, or low battery): `FUN_20078b34(0)` calls `FUN_2005e954(1)`, which drains the
queued writes, runs both savers to completion (`FUN_2004e848`, `FUN_20060698`), writes the GPS records, then the
power-state word [C][E]. In the trace a dial change made just before the key hold was in the EEPROM 0.6 s later.

Power loss:
- No power-fail path exists. The flush routines are called only from shutdown, resets, memory clear, SD load, clone and
  one mode-switch routine (`FUN_2007c288`) [C]. No interrupt handler calls them.
- Abrupt cut 0.8 s after a dial change: the frequency change was lost, every other setting survived, and the radio
  switched itself on when power returned (power-state word still "on") [E].
- Battery dropped to 5.0 V: orderly self power-off about 10 s later, power-state word set to "off" [E]. This is the
  slow polled voltage monitor (`FUN_2000d5b0` / `FUN_2000c6cc`), not a hold-up flush.
- DCIN, BTDET and PWRK are plain detect lines to the CPU (SM p80, p85); no supervisor IC was found by word search [S, not exhaustive].

## 4. Wear and integrity

- Wear levelling exists only for the band slot: the u16 counter at +0x169 increments per commit; when it wraps
  (65536 commits) the slot index advances mod 8, the full record goes to the new slot and 0x3FC80 is written last [C].
- Blocks 0..4 have none; they rely on diff-only byte writes.
- No second copy, no CRC, no sequence number on the state records. Validity is global: signature strings at 0x3D430
  and 0x3FCC0, init flag 6 at 0x355A1, a RAM consistency gate `FUN_200991fc`; any failure runs the full factory
  reset `FUN_2007a1b0` [D][C]. A slot index above 7 is read as 0 [C].
- A torn write leaves a mix of old and new bytes with no detection [I]. The GPS records are the exception: 8-bit sums,
  defaults on mismatch (`FUN_2005e518`).

## 5. Compared with open705 v85 / v86

| | Stock | Ours |
|---|---|---|
| VFO / mode / filter / split | 1.3 s after last change | 60 s after last change |
| AF and other settings | within 0.46 s | 60 s (rstate) |
| Orderly power-off | synchronous flush | synchronous flush |
| Abrupt cut | loses at most 1.5 s of tuning | loses up to 60 s |
| Low battery | orderly self power-off with flush | (check: do we flush on low-battery shutdown?) |
| Integrity | none per record; global reset | two copies, sequence, CRC-32 |
| Wear | byte-diff writes; 8-slot ring for VFO | whole changed pages + header page, alternating copies |
| Resume "on" after power returns | yes | (not checked) |

Suggestions:
1. Shorten the lazy delay. Stock commits VFO state after 1.3 s. Our commit rewrites at least the header page of a 2 KiB
   copy, so 1.3 s is too aggressive for our format, but 5..10 s after the last change is affordable: at one commit per
   10 s of continuous tuning, 8 h a day, alternating copies, the header page of a copy reaches 1M cycles after about 2 years.
2. Better: move the hot state out of the text store into a small binary record ring (for example 8 slots x 64 bytes,
   one physical page each, CRC + sequence per slot, newest valid slot wins). One page write per commit, wear spread 8x,
   and a 2 s debounce becomes cheap. This keeps our CRC advantage and gets stock's latency.
3. Flush on low-voltage shutdown and on a falling BTVIN / DCIN reading, the same way as at POWER-key off. Stock has no
   faster path, so this already matches it; a commit on "DC removed while on battery-less supply" cannot be saved by
   either firmware without measured hold-up time.
4. Consider stock's power-state word behaviour (resume "on" after the supply returns) as a menu option for field use.
5. Keep what we do better: two copies, CRC, sequence. Do not copy stock's in-place diff writes without them.

## 6. Not done

- 1.41 was not traced; earlier notes found its EEPROM call sites identical to 1.40 [D].
- RF gain, SQL, memory-channel writes and menu items were not traced individually.
- Hold-up time of H3R3V after DC removal was not measured (needs the radio).
- The tick base (0.5 ms) is inferred from measured delays, not read from the MTU2 set-up.
