"""Reads the original EMPIRES2.DAT.

The dat is parsed by genieutils (third_party/genieutils) through `dump_dat.cpp`,
which prints the tables the extractors use as JSON (built by datatools.py).
The dat is parsed once per process.
"""
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import datatools  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))

EMPIRES2_DAT = os.path.join(ROOT, 'original_game_1999', 'GAME', 'DATA', 'EMPIRES2.DAT')
DUMPER_SOURCE = os.path.join(HERE, 'dump_dat.cpp')

_cache = None


def load():
    """The parsed dat, as the dumper's JSON. Parsed once per process."""
    global _cache
    if _cache is None:
        dumper = datatools.build('dump_dat', [DUMPER_SOURCE], 'a C++ compiler, zlib and iconv')
        output = subprocess.run([dumper, EMPIRES2_DAT], check=True,
                                capture_output=True, encoding='utf-8').stdout
        _cache = json.loads(output)
    return _cache
