/* rows of the test table owned by t_rf.c / t_tx.c; included twice by tests.c */
#ifdef ROWS_PROTO
T(t_rfbus); T(t_bands); T(t_txreq); T(t_txseq); T(t_txcarrier);
#else
    { "rfbus",    "rf",    "RF/PA serial bus, receive-only patterns", t_rfbus,   10, TF_PWRS, "SCH p89-94, RE one pass [M] (RX_CONTROL 5.2); EMU" },
    { "bands",    "rf",    "receive path: all 29 band rows, then off", t_bands,  30, TF_PWRS, "SCH p89-95 + RE (stock routines run in EMU): RF_PATH.md; EMU" },
    { "txreq",    "tx",    "TX request frames to the sub-CPU",     t_txreq,    10, TF_TX | TF_PWRS, "RE sub fw (inventory 4, pin_map 6); 0x1A frame assumed; EMU" },
    { "txseq",    "tx",    "T/R pins RXS / SCTXS in stock order",  t_txseq,    10, TF_TX | TF_PWRS, "RE FUN_2012269c (tx_jacks 1.2, vu_tx 2); EMU" },
    { "txcarrier", "tx",   "key-up to TXS with DACs 0 (no RF)",    t_txcarrier, 15, TF_TX | TF_PWRS, "RE as txreq + txseq, DAC word tx_jacks 4; EMU" },
#endif
