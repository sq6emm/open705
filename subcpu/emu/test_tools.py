"""tools/dat_aux.py against the project's verified decode of the same container"""
import os, sys, unittest
from common import *
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import dat_aux


class DatAux(unittest.TestCase):
    def test_extract(self):
        aux1, aux2 = dat_aux.extract(open('/in/705E140.dat', 'rb').read())
        self.assertEqual(aux1, AUX1)
        self.assertEqual(aux2, STOCK)

    def test_damaged(self):
        d = bytearray(open('/in/705E140.dat', 'rb').read())
        d[0x9c0100] ^= 1
        with self.assertRaises(ValueError):
            dat_aux.extract(bytes(d))


if __name__ == '__main__':
    unittest.main()
