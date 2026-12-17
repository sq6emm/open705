/* rows of the test table owned by m_cw.c (group m_cw); included twice by tests.c. Not in `run all` (TF_NOAUTO):
 * the automatic run keeps its row count; `run cwkeyer` runs it. */
#ifdef ROWS_PROTO
T(t_cwkeyer);
#else
    { "cwkeyer",  "m_cw",  "CW keyer core timing (simulated time)", t_cwkeyer, 10, TF_NOAUTO, "own code; host tests diag/host" },
#endif
