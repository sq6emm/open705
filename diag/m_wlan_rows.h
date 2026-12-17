/* rows of the test table owned by m_wlan_cmd.c; included twice by tests.c.
 * All TF_NOAUTO: they switch the 2.4 GHz radio on and need an access point, so they are not part of `run all`. */
#ifdef ROWS_PROTO
T(t_wlstart); T(t_wlscan); T(t_wlsta); T(t_wlnet); T(t_wlap);
#else
    { "wlstart",  "m_wlan", "WLAN driver start: role, version, MAC",  t_wlstart,  15, TF_NOAUTO, "RE, QEMU model, TI protocol; EMU" },
    { "wlscan",   "m_wlan", "WLAN scan for access points",            t_wlscan,   20, TF_NOAUTO, "RE, QEMU model, TI protocol; EMU" },
    { "wlsta",    "m_wlan", "WLAN station connect + DHCP (profile)",  t_wlsta,    40, TF_NOAUTO, "RE, QEMU model, TI protocol; EMU" },
    { "wlnet",    "m_wlan", "WLAN DNS + TCP + HTTP GET to the card",  t_wlnet,    90, TF_NOAUTO, "QEMU model, TI protocol; EMU" },
    { "wlap",     "m_wlan", "WLAN access-point role up + restore",    t_wlap,     40, TF_NOAUTO, "RE (FUN_2024f34c), QEMU model; EMU" },
#endif
