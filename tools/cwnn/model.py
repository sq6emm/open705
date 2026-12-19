"""open705 CW reader network (the student): a small copy of EMMdecoder's reader (owner's own code, nn/model.py):
a 2-D conv stack over (time x 32 frequency bins of 25 Hz around the tone), a projection, LayerNorm, a unidirectional
GRU (past only: runs frame by frame on the radio, the state carried) and a CTC output over EMMdecoder's vocabulary.

Differences from the teacher (EMM nn/model.py Reader, 5 M parameters, GRU 3 x 512): channels c1 / c2, ReLU instead
of GELU (cheaper on the A9 and exact in C), GRU hidden / layers configurable. The C inference
(main/modules/cwnn/cwnn_net.c) runs exactly this graph: the export (export.py) folds BatchNorm into the convolutions.
"""
from __future__ import annotations

import re

import torch
from torch import nn

PROSIGNS = ["<AR>", "<SK>", "<BT>", "<KN>", "<HH>", "<AS>", "<BK>", "<SN>", "<CT>", "<KA>", "<VE>"]
CHARS = list(" ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/?.,=+-'():;\"@!&")
VOCAB = ["_"] + CHARS + PROSIGNS + ["*"]          # (EMMdecoder nn/vocab.py) 0 = CTC blank, "*" = unknown
INDEX = {t: i for i, t in enumerate(VOCAB)}
_TOK = re.compile(r"<[A-Z]+>|.")


def encode(text: str) -> list[int]:
    return [INDEX.get(t, INDEX["*"]) for t in _TOK.findall(text.upper())]


def decode(ids) -> str:
    out, prev = [], 0
    for i in ids:
        i = int(i)
        if i != prev and i != 0:
            out.append(VOCAB[i])
        prev = i
    return "".join(out)


class Student(nn.Module):
    def __init__(self, k: int = 32, c1: int = 16, c2: int = 32, hidden: int = 192, layers: int = 2):
        super().__init__()

        def block(i, o, pool):
            m = [nn.Conv2d(i, o, 3, padding=1), nn.BatchNorm2d(o), nn.ReLU()]
            return m + ([nn.MaxPool2d((1, 2))] if pool else [])
        self.cfg = dict(k=k, c1=c1, c2=c2, hidden=hidden, layers=layers)
        self.conv = nn.Sequential(*block(1, c1, False), *block(c1, c1, True), *block(c1, c2, True), *block(c2, c2, True))
        self.proj = nn.Linear(c2 * (k // 8), hidden)
        self.norm = nn.LayerNorm(hidden)
        self.rnn = nn.GRU(hidden, hidden, layers, batch_first=True)
        self.out = nn.Linear(hidden, len(VOCAB))

    CTX = 4     # frames of conv context on each side (4 layers of 3 x 3): the frame-by-frame C version lags 4 frames

    def front(self, x):
        """x [B, T, K] -> GRU input [B, T, hidden]"""
        h = self.conv(x.unsqueeze(1))                     # [B, C, T, K/8]
        h = h.permute(0, 2, 1, 3).flatten(2)              # [B, T, C * K/8] (channel major, then frequency)
        return torch.relu(self.norm(self.proj(h)))

    def forward(self, x, state=None):
        h, state = self.rnn(self.front(x), state)
        return self.out(h), state
