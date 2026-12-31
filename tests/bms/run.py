from pathlib import Path
from shutil import copyfile
from subprocess import run
from tempfile import TemporaryDirectory


HERE = Path(__file__).resolve().parent
MAIN = HERE.parents[1] / 'main'
SOURCES = ('bms', 'bms_ncm', 'bms_lfp', 'bq76920')


def main():
    with TemporaryDirectory(prefix='bms-') as folder:
        build = Path(folder)
        for name in SOURCES:
            for ext in ('.cpp', '.h'):
                file = name + ext
                copyfile(MAIN / 'power' / file, build / file)
        for file in ('fet_action.h', 'protection.h', 'trip.h', 'power_logic.h'):
            copyfile(MAIN / 'power' / file, build / file)
        for file in ('battery_chemistry.h', 'data_structures.h', 'event_types.h'):
            copyfile(MAIN / file, build / file)
        for file in ('host.h', 'test.cpp'):
            copyfile(HERE / file, build / file)
        (build / 'driver').mkdir()
        for file in ('driver/gpio.h', 'esp_rom_sys.h', 'runtime.h', 'power_nvs.h',
                     'i2c_interface.h', 'pins_config.h', 'event_bus.h', 'time_utils.h', 'debug.h'):
            (build / file).write_text('#include "host.h"\n', encoding='utf-8')
        run(['g++', '-std=c++20', '-I.', '-no-pie', '-fsanitize=address,undefined,float-cast-overflow',
             '-fno-sanitize-recover=all', *(s + '.cpp' for s in SOURCES),
             'test.cpp', '-o', 'test_bms'], cwd=build, check=True)
        run(['./test_bms'], cwd=build, check=True, timeout=15)


if __name__ == '__main__':
    main()
