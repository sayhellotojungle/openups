from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory


HERE = Path(__file__).resolve().parent
MAIN = HERE.parents[1] / 'main'


def main():
    with TemporaryDirectory(prefix='charger-') as folder:
        build = Path(folder)
        for header in ('hardware_interface.h', 'i2c_interface.h'):
            (build / header).touch()
        run(['g++', '-std=c++20', '-pthread', '-I.', '-I', str(HERE), '-I', str(MAIN),
             str(HERE / 'test_charger.cpp'), '-o', 'test_charger'], cwd=build, check=True)
        run(['./test_charger'], cwd=build, check=True, timeout=15)


if __name__ == '__main__':
    main()
