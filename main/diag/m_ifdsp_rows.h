/* rows of the test table owned by m_ifdsp.c (group m_ifdsp); included twice by tests.c.
 * mifrx is not part of `run all` (TF_NOAUTO): it needs a DSP that answers status polls and a path for the FPGA tuning
 * word (open sub-CPU firmware), which the plain board of the automatic run does not have: `run m_ifdsp` / `run mifrx`. */
#ifdef ROWS_PROTO
T(t_mifrx); T(t_mifctl);
#else
    { "mifrx",    "m_ifdsp", "IF-DSP receive: start, S-meter, gate",  t_mifrx,   60, TF_PWRS | TF_NOAUTO, "RE (stock trace + builder FUN_2011b120); EMU only" },
    { "mifctl",   "m_ifdsp", "IF-DSP receive: modes + controls",      t_mifctl,  90, TF_PWRS, "RE (builder, live-stepped words); EMU only" },
#endif
