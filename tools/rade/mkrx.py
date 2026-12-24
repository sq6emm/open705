#!/usr/bin/env python3
"""RADE V2 receive pack: cuts the decoder, sync and FARGAN layers out of ezDV's q8_models.bin (the encoder and PitchDNN are for the
transmitter) and writes the matching layer tables.
    mkrx.py <q8_layers.c> <q8_models.bin> <out q8_layers_rx.c> <out RADEW.bin>"""
import re, struct, sys
src, blob = open(sys.argv[1]).read(), open(sys.argv[2], "rb").read()
off = lambda name: min(int(x) for x in re.findall(r"OFF\((\d+)\)", re.search(r"Q8Layer %s_arrays_q8_layers\[\d+\] = \{(.*?)\n\};" % name, src, re.S)[1]))
enc, sync, pitch = off("radeencv2"), off("radesync"), off("pitchdnn")
cut = sync - enc
if cut % 16: raise SystemExit("the cut is not a multiple of 16")
body = blob[32:enc] + blob[sync:pitch]
h = 2166136261
for b in body: h = ((h ^ b) * 16777619) & 0xFFFFFFFF
open(sys.argv[4], "wb").write(blob[:8] + struct.pack("<II", 32 + len(body), h) + blob[16:32] + body)
drop = lambda s, a, b: s[:s.index(a)] + s[s.index(b):]
s = drop(src, "Q8Layer radeencv2_arrays_q8_layers", "Q8Layer radesync_arrays_q8_layers")
s = drop(s, "Q8Layer pitchdnn_arrays_q8_layers", "const size_t q8_models_size")
s = re.sub(r"OFF\((\d+)\)", lambda m: "OFF(%d)" % (int(m[1]) - cut if int(m[1]) >= sync else int(m[1])), s)
s = s.replace('#include "rade_enc_v2_data.h"\n', "").replace('#include "pitchdnn.h"\n', "")
s = re.sub(r"q8_models_size = \d+", "q8_models_size = %d" % (32 + len(body)), s); s = re.sub(r"sum != \d+u", "sum != %du" % h, s)
s = re.sub(r"    rebase_layers\((radeencv2|pitchdnn).*\n", "", s); s = re.sub(r"    for \(i = 0; i < 2; i\+\+\) \{\n.*\n.*\n    \}\n", "", s)
s = re.sub(r"    for \(i = Q8_MODELS_HEADER_BYTES.*\n.*\n", "    (void)h; (void)i;                       /* (open705: the bytes are checked by the pack's CRC-32, rtcore/mod.c mod_data_step) */\n", s)
open(sys.argv[3], "w").write(s.replace("The layer tables for q8_models.bin", "The receive layers only (tools/rade/mkrx.py), for RADEW.bin", 1))
print("RADEW.bin %d bytes" % (32 + len(body)))
