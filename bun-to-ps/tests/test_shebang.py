# SPDX-License-Identifier: GPL-3.0-or-later
"""Scripts whose "#!" interpreter is bun or node (tooling/bun-port/ps5compat/shebang.c)."""
from pathlib import Path
import ctypes
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
COMPAT = ROOT/'tooling/bun-port/ps5compat'

CASES = [
    (b'#!/usr/bin/env bun\n', 1, None),
    (b'#!/usr/bin/env -S bun --smol\n', 1, b'--smol'),
    (b'#!/data/ps5term/bun/bin/bun.elf\n', 1, None),
    (b'#!bun x\n', 1, b'x'),
    (b'#!/usr/bin/env node\n', 1, None),
    (b'#!/usr/bin/env node\r\n', 1, None),
    (b'#!/usr/local/bin/node --no-warnings\n', 1, None),
    (b'#!/usr/bin/env -S node --inspect\n', 1, None),
    (b'#!/usr/bin/env nodejs\n', 0, None),
    (b'#!/bin/sh\n', 0, None),
    (b'#!/usr/bin/env python3\n', 0, None),
    (b'#!/usr/bin/envy bun\n', 0, None),
    (b'#!\n', 0, None),
    (b'echo\n', 0, None),
    (b'#', 0, None),
]


@unittest.skipUnless(shutil.which('cc'), 'needs a host C compiler')
class ShebangBunTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._build = tempfile.TemporaryDirectory()
        lib = os.path.join(cls._build.name, 'libshebang.so')
        subprocess.run(['cc', '-shared', '-fPIC', '-Wall', '-Werror', '-I'+str(COMPAT), '-o', lib,
                        str(COMPAT/'shebang.c')], check=True)
        c = ctypes.CDLL(lib)
        c.ps5compat_shebang_bun.argtypes = [ctypes.c_char_p, ctypes.c_size_t,
                                            ctypes.POINTER(ctypes.c_char_p)]
        c.ps5compat_shebang_bun.restype = ctypes.c_int
        cls.c = c
        cls.free = ctypes.CDLL(None).free
        cls.free.argtypes = [ctypes.c_void_p]

    @classmethod
    def tearDownClass(cls):
        cls._build.cleanup()

    def run_case(self, data):
        extra = ctypes.c_char_p()
        result = self.c.ps5compat_shebang_bun(data, len(data), ctypes.byref(extra))
        value = extra.value
        if extra.value is not None:
            self.free(ctypes.cast(extra, ctypes.c_void_p))
        return result, value

    def test_interpreter_table(self):
        for data, result, extra in CASES:
            with self.subTest(data=data):
                self.assertEqual(self.run_case(data), (result, extra))


if __name__ == '__main__':
    unittest.main()
