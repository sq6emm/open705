/* rows of the test table owned by t_subdiag.c (group subdiag: the FD commands of the open sub-CPU
 * diagnostic firmware; all SKIP while the sub-CPU runs ICOM's firmware) and the one transmit-gate
 * test for that firmware in group tx (body in t_tx.c); included twice by tests.c */
#ifdef ROWS_PROTO
T(t_sdident); T(t_sdself); T(t_sdgpio); T(t_sdled); T(t_sdadc); T(t_sdee); T(t_sdinputs); T(t_sdpll); T(t_sdfpga); T(t_txgate);
#else
    { "sdident",  "subdiag", "open sub fw: identity (FD 01)",       t_sdident,   5, 0,       "open705_sub subfw/diag.c; EMU (real boot block + image)" },
    { "sdself",   "subdiag", "open sub fw: self-test (FD 02)",      t_sdself,   10, 0,       "open705_sub subfw/diag.c; EMU" },
    { "sdgpio",   "subdiag", "open sub fw: GPIO snapshot (FD 03)",  t_sdgpio,    5, 0,       "open705_sub subfw/diag.c, SM p86; EMU" },
    { "sdled",    "subdiag", "open sub fw: RX/TX LEDs (FD 04)",     t_sdled,     5, 0,       "open705_sub subfw/diag.c; EMU" },
    { "sdadc",    "subdiag", "open sub fw: ADC channels (FD 05)",   t_sdadc,     5, 0,       "open705_sub subfw/diag.c; EMU" },
    { "sdee",     "subdiag", "open sub fw: EEPROM counter (FD 06/02)", t_sdee,   10, TF_NOAUTO, "open705_sub subfw/diag.c; EMU; one EEPROM write: not in run all" },
    { "sdinputs", "subdiag", "open sub fw: ladders + inputs (FD 07)", t_sdinputs, 5, TF_PWRS, "open705_sub subfw/diag.c; EMU" },
    { "sdpll",    "subdiag", "open sub fw: PLL lines (FD 10/11/12)", t_sdpll,    5, TF_PWRS, "open705_sub subfw/diag.c (stock register set); EMU" },
    { "sdfpga",   "subdiag", "open sub fw: FPGA word (FD 13/14)",   t_sdfpga,    5, TF_PWRS, "open705_sub subfw/diag.c (stock rule 0x0800247A); EMU" },
    { "txgate",   "tx",      "open sub fw: TX gates (FD 20/21/22)", t_txgate,   10, TF_TX | TF_PWRS, "open705_sub subfw/diag.c; EMU" },
#endif
