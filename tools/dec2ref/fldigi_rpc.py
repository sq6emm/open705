#!/usr/bin/env python3
"""Tiny fldigi XML-RPC client (runs inside the o705-dec2ref container).

Usage: fldigi_rpc [--port N] [--wait SECONDS] METHOD [ARG ...]
  Arguments are typed by prefix: i:123 (int), d:1.5 (double), b:1/b:0 (bool),
  s:text or bare text (string). Bytes results are printed raw (latin-1 decoded).
  --wait N retries the connection for up to N seconds (fldigi start-up).
Examples:
  fldigi_rpc --wait 30 fldigi.version
  fldigi_rpc modem.set_by_name OLIVIA-8-250
  fldigi_rpc modem.set_carrier i:1500
  fldigi_rpc main.set_afc b:0
"""
import sys
import time
import xmlrpc.client


def conv(a):
    if a.startswith("i:"):
        return int(a[2:])
    if a.startswith("d:"):
        return float(a[2:])
    if a.startswith("b:"):
        return a[2:] not in ("0", "false", "False", "")
    if a.startswith("s:"):
        return a[2:]
    return a


def main(argv):
    port = 7362
    wait = 0.0
    while argv and argv[0].startswith("--"):
        opt = argv.pop(0)
        if opt == "--port":
            port = int(argv.pop(0))
        elif opt == "--wait":
            wait = float(argv.pop(0))
        else:
            sys.exit("unknown option " + opt)
    if not argv:
        sys.exit(__doc__)
    method, args = argv[0], [conv(a) for a in argv[1:]]
    proxy = xmlrpc.client.ServerProxy("http://127.0.0.1:%d/" % port)
    deadline = time.time() + wait
    while True:
        try:
            res = getattr(proxy, method)(*args)
            break
        except (ConnectionError, OSError):
            if time.time() >= deadline:
                raise
            time.sleep(0.25)
    if isinstance(res, xmlrpc.client.Binary):
        res = res.data
    if isinstance(res, bytes):
        sys.stdout.write(res.decode("latin-1"))
    elif isinstance(res, (list, tuple)):
        sys.stdout.write("\n".join(str(x) for x in res) + "\n")
    elif res is not None:
        sys.stdout.write(str(res) + "\n")


if __name__ == "__main__":
    main(sys.argv[1:])
