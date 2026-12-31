import subprocess
import sys
import tempfile
from pathlib import Path


here = Path(__file__).resolve().parent
root = here.parents[1]
if len(sys.argv) > 1:
    subprocess.run([sys.executable, here / 'check_descriptor.py', sys.argv[1]], check=True)
with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / 'test_usb'
    subprocess.run([
        'g++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread',
        '-Itests/usb/stubs', '-Imain/usb', '-Imain', 'main/usb/ups_hid_service.cpp',
        'tests/usb/test_usb.cpp', '-o', binary
    ], cwd=root, check=True)
    subprocess.run([binary], check=True)
