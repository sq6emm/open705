/* rows of the test table owned by m_dvdsp_t.c (module DV-DSP); included twice by tests.c.
 * In `run all`: dvver and dvguard only (they need nothing but the version frame, which every DV peer model gives).
 * The others need a peer that behaves like ICOM's DV program: `run m_dvdsp` or `dv <sub-command>`. */
#ifdef ROWS_PROTO
T(t_dvver); T(t_dvmode); T(t_dvloop); T(t_dvvoice); T(t_dvguard); T(t_dvpd); T(t_dvmon); T(t_dvraw);
#else
    { "dvver",    "m_dvdsp", "DV-DSP link: version, identify, status", t_dvver,   25, TF_PWRS, "RE FUN_201fb8e8/201ffc0c; ICOM program on the C55x model" },
    { "dvmode",   "m_dvdsp", "DV-DSP modes: control block, 30/31, 72", t_dvmode,  25, TF_PWRS | TF_NOAUTO, "RE (control setters), stock trace; ICOM program on the C55x model" },
    { "dvloop",   "m_dvdsp", "DV-DSP test pattern loop (74/70 -> 04/08)", t_dvloop, 40, TF_PWRS | TF_NOAUTO, "RE gateway path; ICOM program on the C55x model" },
    { "dvvoice",  "m_dvdsp", "DV-DSP voice records: encode 75/60, decode", t_dvvoice, 50, TF_PWRS | TF_NOAUTO, "RE gateway path; ICOM program on the C55x model" },
    { "dvguard",  "m_dvdsp", "DV-DSP transmit-bit guard (nothing sent)", t_dvguard, 25, TF_PWRS, "own rule; EMU" },
    { "dvpd",     "m_dvdsp", "DV-DSP power-down line DSP_PD and wake-up", t_dvpd,   25, TF_PWRS | TF_NOAUTO, "SCH p84; behaviour: ICOM program on the C55x model" },
    { "dvmon",    "m_dvdsp", "DV-DSP receive monitor (header, slow data)", t_dvmon, 130, TF_PWRS | TF_NOAUTO, "RE FUN_20202128/20205698; EMU (frames as the C55x model reports them)" },
    { "dvraw",    "m_dvdsp", "DV-DSP one raw request (console: dv raw)", t_dvraw,  30, TF_PWRS | TF_NOAUTO, "EMU" },
#endif
