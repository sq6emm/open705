/* rows of the test table owned by m_gps.c (group m_gps); included twice by tests.c.
 * TF_NOAUTO: not part of `run all` - `run m_gps` or `run <name>`. */
#ifdef ROWS_PROTO
T(t_gpsparse); T(t_gpsloc); T(t_gpsinit);
#else
    { "gpsparse", "m_gps", "NMEA parser on built-in sentences",     t_gpsparse,  5, TF_NOAUTO, "NMEA 0183; stock sentence set (RE dispatcher FUN_20212394); EMU" },
    { "gpsloc",   "m_gps", "Maidenhead locator + calendar vectors", t_gpsloc,    5, TF_NOAUTO, "definition of the locator system; EMU" },
    { "gpsinit",  "m_gps", "GPS stock start-up sequence, fix, off", t_gpsinit,  30, TF_NOAUTO, "RE (FUN_2011e22c, 20123254, 20123714), QEMU model; EMU" },
#endif
