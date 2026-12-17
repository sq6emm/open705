/* rows of the test table owned by t_dsp.c; included twice by tests.c */
#ifdef ROWS_PROTO
T(t_fpgaid); T(t_fpga); T(t_ifdsp); T(t_dvdsp); T(t_beep);
#else
    { "fpgaid",   "dsp",   "FPGA config flash id (read-only)",     t_fpgaid,   5, TF_PWRS, "SCH p83, RE (updater FUN_2006a218); EMU" },
    { "fpga",     "dsp",   "FPGA configuration from IC553",        t_fpga,    20, TF_PWRS, "SCH p83, RE FUN_2011d1d4; EMU (probe = stock trace)" },
    { "ifdsp",    "dsp",   "IF-DSP boot + identity words",         t_ifdsp,   40, TF_PWRS, "SCH p81, RE FUN_2011d3e0/201195b0; EMU, HSK timing assumed" },
    { "dvdsp",    "dsp",   "DV-DSP boot + version frame",          t_dvdsp,   25, TF_PWRS, "SCH p84, RE FUN_2011d328; EMU, frame timing assumed" },
    { "beep",     "dsp",   "beep through the IF-DSP (speaker)",    t_beep,    45, TF_PWRS, "RE (words 44/50, stock trace); EMU only, DSP side inferred" },
#endif
