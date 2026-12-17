/* rows of the test table owned by m_ntp.c (group m_ntp); included twice by tests.c.
 * ntpself is pure arithmetic on built-in vectors and is part of `run all`; ntpsync sends one NTP request over
 * WLAN and is TF_NOAUTO (nothing that transmits on WLAN is in the automatic run). */
#ifdef ROWS_PROTO
T(t_ntpself); T(t_ntpsync);
#else
    { "ntpself",  "m_ntp", "NTP packet / era / offset arithmetic",  t_ntpself,   5, 0,         "RFC 4330; EMU" },
    { "ntpsync",  "m_ntp", "one NTP query over WLAN (no RTC write)", t_ntpsync,  20, TF_NOAUTO, "RFC 4330, QEMU model; EMU" },
#endif
