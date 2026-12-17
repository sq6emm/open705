/* rows of the test table owned by m_audio_cmd.c (group m_audio); included twice by tests.c */
#ifdef ROWS_PROTO
T(t_audlink); T(t_audtone); T(t_audrec);
#else
    { "audlink",  "m_audio", "audio link SSIF0 + DMA stream",      t_audlink, 60, 0,     "RE (stock driver 200fed70..), probes; EMU only" },
    { "audtone",  "m_audio", "tone on DCR_PLAY (speaker path)",    t_audtone, 60, 0,     "RE FUN_200ffe2c, QEMU SHARC run; EMU only, audibility unproven" },
    { "audrec",   "m_audio", "DCX_REC capture + WAV on the card",  t_audrec,  60, 0,     "RE FUN_200ffd54; EMU only" },
#endif
