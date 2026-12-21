"""Builds the data tools written in C++ (tools/data/CMakeLists.txt) with CMake
on first use, and again when their sources change.
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BUILD_DIR = os.path.join(ROOT, 'build', 'data-tools')


def path(target):
    return os.path.join(BUILD_DIR, target + ('.exe' if os.name == 'nt' else ''))


def build(target, sources, needs):
    """The path of the tool `target`, built if it is missing or older than any
    of `sources`. Where none of the sources is there (the Windows download), the
    tool given is used. `needs` names what building it takes, for the error."""
    tool = path(target)
    present = [s for s in sources if os.path.exists(s)]
    if os.path.exists(tool) and (not present or
                                 os.path.getmtime(tool) > max(os.path.getmtime(s) for s in present)):
        return tool
    try:
        subprocess.run(['cmake', '-S', HERE, '-B', BUILD_DIR, '-DCMAKE_BUILD_TYPE=Release'],
                       check=True, stdout=subprocess.DEVNULL)
        # A bounded number of jobs: a bare --parallel is unbounded under make.
        jobs = str(min(4, os.cpu_count() or 1))
        subprocess.run(['cmake', '--build', BUILD_DIR, '--target', target, '--parallel', jobs],
                       check=True, stdout=subprocess.DEVNULL)
    except FileNotFoundError:
        sys.exit('cmake not found: install CMake to build the data tools')
    except subprocess.CalledProcessError:
        sys.exit('building %s failed (it needs %s)' % (target, needs))
    return tool
