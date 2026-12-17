# v24 plan: front-panel MULTI / FUNCTION / QUICK / M.SCOPE (owner request 2026-12-14)

Map from a read-only investigation. The paths are in main/firmware/.

## Key codes (O705_EV_KEY = 0x10+bit)

| Key | Code | Source |
|---|---|---|
| MULTI push | 0x11 | KI0 code 2. SM p77/p78. |
| MULTI turn | EV_KNOB id 1 | Moves in detents. |
| MENU | 0x13 | Stock key table only (SW BOARD is not in the SM). |
| FUNCTION | 0x17 | Stock key table only. |
| M.SCOPE | 0x18 | Stock key table only. |
| QUICK | 0x19 | Stock key table only. |
| EXIT | 0x1A | Stock key table only. |

## Dispatch

- main/firmware/app/input.c:188-205 is the pkeys[] table and input.c:207-232 is pkey_act.
- Short press acts on RELEASE, long press on HOLD.
- MULTI outside list screens shows "MULTI menu not available yet" (input.c:220, 306).
- FUNCTION and QUICK show "not available yet" (input.c:196, 198).
- M.SCOPE works: A_SCOPE in lay.c:492-496. The first press with the scope off only starts the scope; fix it so it also opens SCOPE.

## Reuse

- Screen layouts: main/firmware/ui/*.LAY, built in (ui_builtin.h). Screen enum: ui.h:76. Screen switch: ui_go at lay.c:244.
- W_LIST, 5 rows (GROUP.LAY, CHOICE.LAY). MULTI already drives selection/apply there.
- Settings engine: main/firmware/app/menu.c. Items: {group, kind, id, name, cfg}. get/put are static.
  - A quick list should be a list of item IDs inside menu.c, plus an in-place put(id, get(id)±1).
- POPUP.LAY: knob value pop-up with a 1.8 s timeout. Good as the value display while MULTI turns.

## Menus

- **QUICK:** a list. Items:
  - RF power I_TXPWR
  - Mic gain I_MICG
  - TX bandwidth I_TXBW
  - Mic gate I_MGATE
  - TX EQ on I_EQTXON
  - RX EQ on I_EQRXON
  - AGC I_AGC
  - Span I_SPAN
  - REF I_REF

  Turn MULTI to select; push to open CHOICE/EDIT.
- **FUNCTION:** a grid of tiles (like BAND.LAY), each one tap. Tiles:
  - P.AMP
  - ATT
  - NB
  - NR
  - AGC next
  - FILTER next
  - MUTE
  - VFO A/B
  - 2D/3D
  - Equalizer group
- **MULTI push:** a context pop-up of 3-4 rows. Turning MULTI changes the selected row in place; push or EXIT closes.
  - Home screen: RF power, Mic gain, Filter, AGC.
  - SCOPE screen: Span, REF.

## Docs

docs/UI_PHYSICAL_KEYS.md is stale; it describes the diag UI. Update it.
