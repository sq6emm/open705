/* rows of the test table owned by m_power_ui.c (group m_power); included twice by tests.c */
#ifdef ROWS_PROTO
T(t_pwsense); T(t_pwchip); T(t_pwusbint);
#else
    { "pwsense",  "m_power", "supply sense: pins + BTVIN + pack",  t_pwsense,  5, 0, "SCH, RE FUN_2000b770/2000df34; EMU" },
    { "pwchip",   "m_power", "charger id + status + ADC (read)",   t_pwchip,   5, 0, "RE FUN_20019e40 (register set); EMU (QEMU model)" },
    { "pwusbint", "m_power", "USB detector INT line P5_10 (read)", t_pwusbint, 5, 0, "SCH only: stock never reads the pin; EMU level = model default" },
#endif
