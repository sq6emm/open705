"""shared fixtures for the tests"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stm32l0 import SubMcu, SubFault, FLASH
from host import HostLink, PyUpdater, key_for_image

STOCK = open('/in/sub_stock.bin', 'rb').read()
AUX1 = open('/in/dec/aux1.application.bin', 'rb').read()
BOOT = STOCK[:0x2000]
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'out')


def load(name):
    with open(os.path.join(OUT, name), 'rb') as f:
        return f.read()


def blank_app():
    """ICOM boot block + erased application (what an interrupted update leaves)"""
    return BOOT + bytes(0xE000)


def mk(image=STOCK, **kw):
    sub = SubMcu(image, **kw)
    return sub, HostLink(sub)


def mkmain(image=STOCK, **kw):
    """sub model + emulated RZ/A1H running the compiled subprog module"""
    from rza1 import Main
    sub = SubMcu(image, **kw)
    with open(os.path.join(OUT, '..', 'build', 'mainprog.bin'), 'rb') as f:
        prog = f.read()
    m = Main(sub, prog)
    sub.run(2000000)
    return sub, m


def in_updater(sub):
    """True when the boot block updater answers 'ICOM4075S' with 0x55"""
    return PyUpdater(HostLink(sub)).enter(send_a2=False, timeout_ms=600)
