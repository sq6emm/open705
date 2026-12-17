/* rows of the test table owned by m_bt.c (group m_bt); included twice by tests.c */
#ifdef ROWS_PROTO
T(t_m_btinfo); T(t_m_btradio);
#else
    { "btinfo",   "m_bt",  "Bluetooth driver: boot sequence + info", t_m_btinfo,  15, 0,         "RE (state table 0x202d8d2c), QEMU model; EMU" },
    { "btradio",  "m_bt",  "Bluetooth radio enable/disable (01, 28)", t_m_btradio, 15, TF_NOAUTO, "RE, QEMU model; EMU; enables the 2.4 GHz radio" },
#endif
