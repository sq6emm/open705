#!/usr/bin/env python3
"""open705 - int8 weights for the mini-FARGAN of ezDV (docs/FREEDV_RADE.md phase 2). Docker only (o705-radeloss:1: numpy).

ezDV PR #62 (github.com/tmiw/ezDV, branch rade-v2, head 4b93260, tools/rade_models/fargan_data.c) carries a quarter-width FARGAN as a
float export (every layer `*_weights_float`, Opus's generated-file layout; ezDV quantises it to its own PIE format). open705 runs Opus's
own int8 kernels (vec_neon.h cgemv8x4), so this tool quantises the float layers the way Opus's exporter does
(dnn/torch/weight-exchange/wexchange/c_export/common.py of Opus 1.6.1: compute_scaling, quantize_weight, print_linear_layer, and the
`unquantized` list of dnn/torch/fargan/dump_fargan_weights.py):

    scale[o]   = max(max_i |W[i,o]| / 127, max_i |W[2i,o] + W[2i+1,o]| / 129)
    Wq         = round(W / scale)                        (int8; Opus: an error when out of range)
    int8 order = W.reshape(in/4, 4, out/8, 8).transpose(2, 0, 3, 1)      (the 8x4 blocks of cgemv8x4)
    subias[o]  = bias[o] - sum_i Wq[i,o] * scale[o]      (the x86 unsigned-activation path; written for completeness)
    _scale[o]  = scale[o] / 127

    fargan_q8.py check <generated data .c>           re-quantise every dense layer that carries float + int8 copies (rade_c's
                                                     data files do) and compare with the exporter's own int8 / subias / scale
    fargan_q8.py convert <ezdv fargan_data.c> <dir>  write <dir>/fargan_mini_data.h (sizes, struct FARGAN, include guard FARGAN_DATA_H:
                                                     <dir>/fargan_mini_init.c = init_fargan() alone;
                                                     force-included, it replaces Opus's header), <dir>/fargan_mini_data.c (the arrays +
                                                     fargan_arrays[] + init_fargan(), Opus's generated layout, int8 only - no float
                                                     copies of quantised layers) and <dir>/fargan_mini.bin (the same as an Opus weight
                                                     blob: parse_weights() / fargan_load_model())
    fargan_q8.py blob <generated data .c> <out.bin> [--int8]   any generated data file as a weight blob (--int8: leave out the
                                                     float copies of quantised layers = Opus's DISABLE_DEBUG_FLOAT build)
"""
import hashlib, re, struct, sys
import numpy as np

UNQUANTIZED = {"cond_net_pembed", "cond_net_fdense1", "sig_net_cond_gain_dense", "sig_net_gain_dense_out"}   # dump_fargan_weights.py
CTYPE = {"float": ("float", 0), "opus_int8": ("int8", 3), "int": ("int", 1)}                               # nnet.h WEIGHT_TYPE_*
WT = {"float": 3, "int8": 1, "int": 0, "qweight": 4, "uint8": 2}


def parse(path):
    """arrays {name: (ctype, np.array)}, layers [(model field, bias, subias, int8, float, idx, diag, scale, nin, nout)], header text"""
    src = open(path).read()
    arrs = {}
    for m in re.finditer(r"(?:static )?const (float|opus_int8|int) (\w+)\[(\d+)\] = \{([^}]*)\};", src):
        ty, name, n, body = m.group(1), m.group(2), int(m.group(3)), m.group(4)
        v = np.array([float(x) for x in body.replace("\n", " ").split(",") if x.strip()], dtype=np.float64)
        if len(v) != n: raise SystemExit("%s: %d values, declared %d" % (name, len(v), n))
        arrs[name] = (ty, v)
    lay = []
    for m in re.finditer(r"linear_init\(&model->(\w+),\s*arrays,\s*([^;]*?)\)\) return 1;", src):
        a = [x.strip() for x in m.group(2).split(",")]
        q = [None if x == "NULL" else x.strip('"') for x in a[:7]]
        lay.append((m.group(1), *q, int(a[7]), int(a[8])))
    return arrs, lay


def scaling(W):
    nin, nout = W.shape
    assert nin % 4 == 0 and nout % 8 == 0, (nin, nout)
    mx = np.max(np.abs(W), axis=0)
    ms = np.max(np.abs(W[:nin:2] + W[1:nin:2]), axis=0)
    return np.maximum(mx / 127, ms / 129)


def quantize(W, bias):
    """(int8 in 8x4 order, subias, final scale) as Opus's print_linear_layer(quantize=True, scale=None)"""
    nin, nout = W.shape
    sc = scaling(W)
    Wq = np.round(W / (sc + np.float32(1e-30))).astype(int)
    if Wq.max() > 127 or Wq.min() <= -128: raise SystemExit("value out of bounds in quantize_weight")
    Wq = np.clip(Wq, -128, 127)
    blk = Wq.reshape((nin // 4, 4, nout // 8, 8)).transpose((2, 0, 3, 1)).reshape(-1)
    sub = (np.zeros(nout) if bias is None else bias) - np.sum(Wq * sc, axis=0)
    return blk.astype(np.int8), sub.astype(np.float32), (sc / 127).astype(np.float32)


def check(path):
    arrs, lay = parse(path)
    n = 0; worst = 0
    for (fld, bias, sub, i8, fl, idx, diag, scl, nin, nout) in lay:
        if not (i8 and fl and idx is None and fl in arrs and i8 in arrs): continue
        W = arrs[fl][1].astype(np.float32).reshape(nin, nout)
        b = arrs[bias][1].astype(np.float32) if bias else None
        q, s, c = quantize(W, b)
        d8 = int(np.max(np.abs(q.astype(int) - arrs[i8][1].astype(int))))
        ds = float(np.max(np.abs(c - arrs[scl][1]) / np.maximum(np.abs(arrs[scl][1]), 1e-30)))
        dsub = float(np.max(np.abs(s - arrs[sub][1]))) if sub else 0.0
        print("%-28s %4d x %4d  int8 max |diff| %d (%d of %d differ)  scale rel %.1e  subias abs %.1e" %
              (fld, nin, nout, d8, int(np.sum(q.astype(int) != arrs[i8][1].astype(int))), q.size, ds, dsub))
        n += 1; worst = max(worst, d8)
    print("checked %d dense layers: worst int8 difference %d" % (n, worst))
    return 0 if n and worst <= 1 else 1


def fmt(ty, name, v, debug=False):
    out = []
    if debug: out.append("#ifndef DISABLE_DEBUG_FLOAT")
    out.append("#define WEIGHTS_%s_DEFINED\n#define WEIGHTS_%s_TYPE WEIGHT_TYPE_%s" % (name, name, CTYPE[ty][0]))
    if ty == "float": vals = ["%.9g" % float(x) for x in v]
    else: vals = ["%d" % int(x) for x in v]
    rows = [", ".join(vals[i:i + 8]) for i in range(0, len(vals), 8)]
    out.append("static const %s %s[%d] = {\n    %s\n};" % (ty, name, len(v), ",\n    ".join(rows)))
    if debug: out.append("#endif /*DISABLE_DEBUG_FLOAT*/")
    return "\n".join(out) + "\n"


def blob(entries):
    """Opus weight blob (nnet.h WeightHead, parse_lpcnet_weights.c): 64-byte head "DNNw", version 0, type, size, block_size, name[44]"""
    b = bytearray()
    for name, ty, data in entries:
        raw = data.tobytes()
        blk = (len(raw) + 63) // 64 * 64
        nm = name.encode()
        if len(nm) > 43: raise SystemExit("name too long: " + name)
        b += b"DNNw" + struct.pack("<iiii", 0, WT[ty], len(raw), blk) + nm + b"\0" * (44 - len(nm))
        b += raw + b"\0" * (blk - len(raw))
    return bytes(b)


def npy(ty, v):
    return v.astype({"float": np.float32, "int8": np.int8, "int": np.int32}[ty])


def convert(path, odir):
    arrs, lay = parse(path)
    sha = hashlib.sha256(open(path, "rb").read()).hexdigest()
    hdr_src = open(path).read()
    out_arrays = []          # (name, ctype, values)
    inits = []
    for (fld, bias, sub, i8, fl, idx, diag, scl, nin, nout) in lay:
        if idx or diag or i8: raise SystemExit("%s: expected a float-only dense layer" % fld)
        W = arrs[fl][1].astype(np.float32).reshape(nin, nout)
        b = arrs[bias][1].astype(np.float32) if bias else None
        if fld in UNQUANTIZED:
            out_arrays.append((fl, "float", W.reshape(-1)))
            if bias: out_arrays.append((bias, "float", b))
            inits.append('linear_init(&model->%s,arrays,%s,NULL,NULL,"%s",NULL,NULL,NULL,%d,%d)' %
                         (fld, '"%s"' % bias if bias else "NULL", fl, nin, nout))
        else:
            q, s, c = quantize(W, b)
            out_arrays += [(fld + "_weights_int8", "opus_int8", q), (fld + "_subias", "float", s), (fld + "_scale", "float", c)]
            if bias: out_arrays.append((bias, "float", b))
            inits.append('linear_init(&model->%s,arrays,%s,"%s_subias","%s_weights_int8","%s_weights_float",NULL,NULL,"%s_scale",%d,%d)' %
                         (fld, '"%s"' % bias if bias else "NULL", fld, fld, fld, fld, nin, nout))
    # the sizes header: Opus's fargan_data.h layout, from the source's layers (GRU sizes = recurrent inputs)
    L = {f: (nin, nout) for (f, *_r, nin, nout) in lay}
    defs = [("COND_NET_PEMBED_OUT_SIZE", L["cond_net_pembed"][1]), ("COND_NET_FDENSE1_OUT_SIZE", L["cond_net_fdense1"][1]),
            ("COND_NET_FCONV1_OUT_SIZE", L["cond_net_fconv1"][1]), ("COND_NET_FCONV1_IN_SIZE", L["cond_net_fdense1"][1]),
            ("COND_NET_FCONV1_STATE_SIZE", "(%d * (2))" % L["cond_net_fdense1"][1]), ("COND_NET_FCONV1_DELAY", 1),
            ("COND_NET_FDENSE2_OUT_SIZE", L["cond_net_fdense2"][1]),
            ("SIG_NET_COND_GAIN_DENSE_OUT_SIZE", L["sig_net_cond_gain_dense"][1]),
            ("SIG_NET_FWC0_CONV_OUT_SIZE", L["sig_net_fwc0_conv"][1]), ("SIG_NET_FWC0_GLU_GATE_OUT_SIZE", L["sig_net_fwc0_glu_gate"][1])]
    for g in (1, 2, 3):
        n = L["sig_net_gru%d_recurrent" % g][0]
        defs += [("SIG_NET_GRU%d_OUT_SIZE" % g, n), ("SIG_NET_GRU%d_STATE_SIZE" % g, n)]
    defs += [("SIG_NET_GRU%d_GLU_GATE_OUT_SIZE" % g, L["sig_net_gru%d_glu_gate" % g][1]) for g in (1, 2, 3)]
    defs += [("SIG_NET_SKIP_GLU_GATE_OUT_SIZE", L["sig_net_skip_glu_gate"][1]), ("SIG_NET_SKIP_DENSE_OUT_SIZE", L["sig_net_skip_dense"][1]),
             ("SIG_NET_SIG_DENSE_OUT_OUT_SIZE", L["sig_net_sig_dense_out"][1]), ("SIG_NET_GAIN_DENSE_OUT_OUT_SIZE", L["sig_net_gain_dense_out"][1])]
    for k, v in defs:                                  # the source's own header values must agree where it has them
        m = re.search(r"#define %s (\S+)" % k, hdr_src)
        if m and str(m.group(1)) != str(v): raise SystemExit("%s: %s vs %s" % (k, m.group(1), v))
    note = ("/* GENERATED by tools/rade/fargan_q8.py convert - do not edit. Source: ezDV (github.com/tmiw/ezDV, PR #62, branch rade-v2,\n"
            " * head 4b93260) tools/rade_models/fargan_data.c sha256 %s: the quarter-width FARGAN trained for ezDV by\n"
            " * Mooneer Salem (GPL-3.0, the ezDV firmware's licence), float; quantised here to Opus's int8 format (Opus 1.6.1 wexchange rules).\n"
            " * The network code is Opus's dnn/fargan.c unchanged (BSD-3-Clause); only the sizes differ. */\n" % sha)
    h = [note, "#ifndef FARGAN_DATA_H\n#define FARGAN_DATA_H\n\n#include \"nnet.h\"\n\n#define FARGAN_MINI 1\n"]
    h += ["#define %s %s" % (k, v) for k, v in defs]
    h.append("\ntypedef struct {\n" + "".join("    LinearLayer %s;\n" % f for (f, *_r) in lay) + "} FARGAN;\n")
    h.append("int init_fargan(FARGAN *model, const WeightArray *arrays);\n\n#endif /* FARGAN_DATA_H */\n")
    open(odir + "/fargan_mini_data.h", "w").write("\n".join(h))
    c = [note, '#ifdef HAVE_CONFIG_H\n#include "config.h"\n#endif\n#include "nnet.h"\n#include "fargan_data.h"\n\n#ifndef USE_WEIGHTS_FILE\n']
    for name, ty, v in out_arrays: c.append(fmt(ty, name, v))
    c.append("const WeightArray fargan_arrays[] = {\n" +
             "".join('    {"%s", WEIGHT_TYPE_%s, sizeof(%s), %s},\n' % (n, CTYPE[t][0], n, n) for n, t, _ in out_arrays) +
             "    {NULL, 0, 0, NULL}\n};\n#endif /* USE_WEIGHTS_FILE */\n")
    c.append("int init_fargan(FARGAN *model, const WeightArray *arrays) {\n" + "".join("    if (%s) return 1;\n" % x for x in inits) +
             "    return 0;\n}\n")
    open(odir + "/fargan_mini_data.c", "w").write("\n".join(c))
    open(odir + "/fargan_mini_init.c", "w").write(note + "/* init_fargan() only (the weights come from fargan_mini.bin at run time) */\n" + c[-1])
    ent = [(n, CTYPE[t][0], npy(CTYPE[t][0], v)) for n, t, v in out_arrays]
    open(odir + "/fargan_mini.bin", "wb").write(blob(ent))
    mac = sum(nin * nout for (f, *_r, nin, nout) in lay if f != "cond_net_pembed")
    i8b = sum(v.size for n, t, v in out_arrays if t == "opus_int8"); fb = sum(4 * v.size for n, t, v in out_arrays if t == "float")
    cond = sum(nin * nout for (f, *_r, nin, nout) in lay if f.startswith("cond_net") and f != "cond_net_pembed")
    print("mini-FARGAN: %d layers, int8 %d B + float %d B; MAC a frame: cond %d (x1) + signal %d (x4) = %d -> %.1f MMAC/s" %
          (len(lay), i8b, fb, cond, mac - cond, cond + 4 * (mac - cond), (cond + 4 * (mac - cond)) * 100 / 1e6))


def blobcmd(path, outp, int8):
    arrs, lay = parse(path)
    src = open(path).read()
    dbg = set()
    if int8:                                           # the float copies a DISABLE_DEBUG_FLOAT build leaves out
        for m in re.finditer(r"#ifndef DISABLE_DEBUG_FLOAT\s*#define WEIGHTS_(\w+)_DEFINED", src): dbg.add(m.group(1))
    ent = [(n, CTYPE[t][0], npy(CTYPE[t][0], v)) for n, (t, v) in arrs.items() if n not in dbg]
    open(outp, "wb").write(blob(ent))
    print("%s: %d arrays (%d left out), %d bytes" % (outp, len(ent), len(dbg), sum(e[2].nbytes for e in ent)))


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["check"] and len(a) == 2: sys.exit(check(a[1]))
    if a[:1] == ["convert"] and len(a) == 3: sys.exit(convert(a[1], a[2]))
    if a[:1] == ["blob"] and len(a) in (3, 4): sys.exit(blobcmd(a[1], a[2], "--int8" in a))
    sys.exit(__doc__)
