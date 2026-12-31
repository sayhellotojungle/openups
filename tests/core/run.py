from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[2]
with TemporaryDirectory() as folder:
    for case in ['core', 'power']:
        exe = Path(folder) / case
        run(['g++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-pthread', '-O1', '-g', '-fno-omit-frame-pointer', '-no-pie', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-Imain', f'tests/{case}/test_{case}.cpp', 'main/utils.cpp', '-o', exe], cwd=root, check=True)
        run([exe], check=True)
        print(case, 'passed')
