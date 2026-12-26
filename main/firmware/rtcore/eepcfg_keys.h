/* open705 product firmware - the settings store's compact stored form (20261222v92; docs/EEPROM_PRODUCT_SETTINGS.md 4.5).
 *
 * The RAM text (what SETTINGS_GET / PUT, the application and the RT-core modules see) always has the long keys and every value. What goes
 * into block S is shorter, so more 256-byte pages above the text stay free for the hot ring (rtcore/eepcfg.c "hot ring"):
 *   1. KEY_TABLE: the long key -> a short code. A code starts with an upper-case letter, a long key is [a-z0-9_] only: no collision, and a
 *      line with a key that is in neither list (a newer image's) is kept as it is, both ways. rstk<N> (N = 0..99) is "K<N>" (no table row).
 *   2. DEF_TABLE: a line "key=value" whose value is the key's built-in default is NOT stored (a missing key = the default: the application
 *      and the modules start on their defaults and take a stored key over them; MENU > "Keep settings" puts every managed key, the
 *      store then drops the ones that equal the default again). ONLY keys whose load in the application has no side effect on the RT-core
 *      (menu.c set_load_key: a plain variable); the test fw-state `compact_defaults` compares this table with the firmware's own defaults.
 *   3. rstate / rstk<N>: a register "<hz>,<mode>,<fil>" is stored as "<hz><mode letter><fil>" (7074000,usbd,1 -> 7074000D1).
 * Every step is checked line by line when the text is written (it must expand to exactly the same line, else the line is stored as it is).
 * The reader accepts the old long form, the compact form and a mix of both (an older image that wrote long keys into a compact text):
 * a later line of the same key wins, as in the RAM text.
 *
 * Add a key: a new KEY_TABLE row (a new unique code) is free to add at any time; NEVER change or reuse a code or a default that has
 * shipped (a stored text would change its meaning): tests emu/fw/test_fw_state.py `compact_*` check the uniqueness and the defaults. */
#ifndef EEPCFG_KEYS_H
#define EEPCFG_KEYS_H

#define KEY_TABLE(K) \
    K("bl", "Bl") K("theme", "Th") K("home", "Ho") K("aa", "Aa") K("bootmute", "Bm") K("af", "Af") K("mute", "Mu") K("aflimit", "Al") \
    K("agc", "Ag") K("step", "St") K("mstep", "Ms") K("dialdiv", "Dd") K("scope3d", "S3") K("scopeauto", "Sa") K("wfmap", "Wm") \
    K("range", "Rg") K("wfspeed", "Wf") K("speed3d", "Sp") K("scopeacc", "Sc") K("smooth", "Sm") K("meterstyle", "Mt") K("meterdyn", "Md") \
    K("pep", "Pp") K("smeterdbm", "Sd") K("widespan", "Wd") K("rows3d", "R3") K("depth3d", "D3") K("amp3d", "A3") \
    K("xvtr1", "X1") K("xvtr2", "X2") K("xvtr3", "X3") K("xvtr4", "X4") \
    K("cwprac", "Cp") K("cwmode", "Cm") K("cwwpm", "Cw") K("cwweight", "Cg") K("cwratio", "Cr") K("cwrev", "Cv") K("cwpitch", "Ch") \
    K("cwlevel", "Cl") K("txpower", "Tp") K("cwbkin", "Cb") K("ssbbw", "Sb") K("cessb", "Ce") K("cessblvl", "Cd")   /* 20261225 (issue 12): CESSB, its level (no DEF_TABLE rows: their load sends RT-core keys) */ \
    K("eqtx", "E0") K("eqtxl", "E1") K("eqtxm", "E2") K("eqtxh", "E3") K("eqrx", "E4") K("eqrxl", "E5") K("eqrxm", "E6") K("eqrxh", "E7") \
    K("micgate", "Mg") K("splitofs", "Sf") K("pmrtx", "Px") K("fmtmode", "Fm") K("fmtone", "Ft") K("fmdcs", "Fd") K("fmdcsp", "Fp") \
    K("wlan", "Wl") K("wlanssid", "Wi") K("wlanpass", "Wk") K("wlansec", "Wc") K("wlanport", "Wo") K("wlanctrl", "Wt") K("wlanptt", "Wa") \
    K("wlanapssid", "Ai") K("wlanappass", "Ak") K("wlanapsec", "Ac") K("wlanapch", "Ah") \
    K("bt", "Bt") K("btname", "Bn") K("btpin", "Bi") K("btctrl", "Bc") K("btptt", "Bp") \
    K("bthsauto", "Ha") K("bthsaf", "Hf") K("bthslvl", "Hl") K("bthsmic", "Hc") K("bthsptt", "Hp") K("bthstot", "Ht") K("bthsidle", "Hi") \
    K("timesrc", "Ts") K("gpson", "Gp") K("ntpsrv", "Ns") K("mycall", "Mc") K("mygrid", "Mr") K("pskrep", "Pr") K("wsprnet", "Wn") \
    K("sendout", "Zo") K("sendin", "Zi") K("txdelayhf", "Zh") K("txdelay50", "Z5") K("txdelay144", "Z1") K("txdelay430", "Z4") K("txair", "Zx") K("region", "Zg") \
    K("aprs", "Pa") K("aprstx", "Pt") K("aprscall", "Pc") K("aprssym", "Py") K("aprscmt", "Pm") K("aprspath", "Ph") K("aprsint", "Pi") \
    K("aprspos", "Po") K("aprslat", "Pl") K("aprslon", "Pn") K("aprsfreq", "Pf") K("dprs", "Dp") K("dprsr1", "Dq") K("dprsr2", "Dr") \
    K("pmrch", "Qc") K("pmrtones", "Qt") K("pmrsql", "Qs") K("dgq65", "Gq") \
    K("txmicslot", "Tm") K("micssb", "M1") K("micam", "M2") K("micfm", "M3") K("micbtssb", "M4") K("micbtam", "M5") K("micbtfm", "M6") \
    K("recsplit", "Rv") K("rectx", "Ry")                     /* 20261225 (issue 7): the recorder's split minutes, TX recorded (rtcore/rec.c) */ \
    K("rbnfeed", "Rf") K("rbnport", "Rn") K("rstate", "Rs") K("eeporig", "Eo") K("cfgver", "Cf") \
    K("apo", "Ap") K("bltimer", "Bb")                          /* 20261222v94: auto power off (min), backlight timer (s) */ \
    K("meterpeak", "Mk")                                       /* 20261222v96: the METER screen's peak-hold ghost needle */\
    K("civaddr", "Va") K("civtrv", "Vt") K("civecho", "Ve") K("btecho", "Vb") K("civxvrf", "Vx") K("civdgpush", "Vp")   /* 20261223v04: CI-V address, transceive, USB / BT echo back, the frequency on a TRV band (rtcore/civ.c) */ \
    K("dupdir", "Du") K("dupofshf", "D0") K("dupofs50", "D5") K("dupofs144", "D1") K("dupofs430", "D4") K("fmsqltype", "Fq")   /* 20261225 (issue #8): duplex, the offsets per band group, the FM squelch type (app/fmrep.c; no DEF_TABLE rows: their load sends RT-core keys) */

/* the built-in default of a key whose absence is the same as this value (see 2. above). The rows are the application's own defaults
 * (blank store, menu.c set_commit): test fw-state `compact_defaults`.
 * 2026-12-22: the row of `region` (value 1) of 20261222v93..v98 is gone ON PURPOSE: the default of `region` is no longer one value (IARU R1, or
 * Japan = 4 under a J-keyed bootloader, rtcore/tx.c tx_reg_def), so an operator's explicit region=1 must be STORED ("Zg=1") or a J radio
 * would fall back to Japan. A text of v92..v98 without the key still means "the default" - on an E radio R1, exactly as before. */
#define DEF_TABLE(D) \
    D("bl", "60") D("theme", "day") D("home", "main") D("aa", "1") D("bootmute", "0") D("af", "51") D("mute", "0") D("aflimit", "255") \
    D("agc", "mid") D("step", "100") D("mstep", "0") D("scope3d", "0") D("scopeauto", "1") D("wfmap", "classic") D("range", "60") \
    D("wfspeed", "1") D("speed3d", "1") D("scopeacc", "avg") D("smooth", "2") D("meterstyle", "bar") D("meterdyn", "analog") D("pep", "0") \
    D("smeterdbm", "0") D("rows3d", "64") D("depth3d", "70") D("amp3d", "50") \
    D("xvtr1", "v2,XVTR1,0,0,0,0,0") D("xvtr2", "v2,XVTR2,0,0,0,0,0") D("xvtr3", "v2,XVTR3,0,0,0,0,0") D("xvtr4", "v2,XVTR4,0,0,0,0,0") \
    D("txpower", "10") D("cwbkin", "0") D("splitofs", "0") D("fmtmode", "0") D("fmtone", "885") D("fmdcs", "023") D("fmdcsp", "n") \
    D("apo", "0") D("bltimer", "0") D("cfgver", "1") D("meterpeak", "0")

/* 4. a band stack rstk<N> = "<pos>;<r0>;<r1>;<r2>": a register equal to the band's built-in one is stored empty ("0;7074000D1;;"), a stack that is
 *    the built-in one entirely is not stored. The built-in registers (app/radio.c stack_init: rad_bands[N].def / .mode FIL2, stk_data USB-D FIL1,
 *    stk_cw CW FIL2), band 0 = 630 m .. 14 = 70 cm: B(register 0 Hz, its mode, register 1 Hz, register 2 Hz); test `compact_stacks` compares them
 *    with the application's own tables */
#define BAND_STACKS(B) \
    B(474200u, "usb", 474200u, 475000u) B(1850000u, "lsb", 1840000u, 1830000u) B(3700000u, "lsb", 3573000u, 3530000u) \
    B(5357000u, "usb", 5357000u, 5352000u) B(7100000u, "lsb", 7074000u, 7030000u) B(10136000u, "usb", 10136000u, 10116000u) \
    B(14200000u, "usb", 14074000u, 14030000u) B(18130000u, "usb", 18100000u, 18080000u) B(21200000u, "usb", 21074000u, 21030000u) \
    B(24940000u, "usb", 24915000u, 24900000u) B(28500000u, "usb", 28074000u, 28030000u) B(50150000u, "usb", 50313000u, 50090000u) \
    B(70200000u, "usb", 70154000u, 70030000u) B(145500000u, "fm", 144174000u, 144050000u) B(433500000u, "fm", 432174000u, 432050000u)

/* the mode letters of a register (app/radio.c rs_mode[]: lsb usb cw cwr rtty rttyr am fm wfm dv usbd) */
#define MODE_NAMES { "lsb", "usb", "cw", "cwr", "rtty", "rttyr", "am", "fm", "wfm", "dv", "usbd" }
#define MODE_LETTERS "lucrtyafwdD"

#endif
