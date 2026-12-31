from pathlib import Path
from tempfile import TemporaryDirectory
from subprocess import run
import re

root = Path(__file__).resolve().parents[2]
main = root / 'main'
power = main / 'power'


def layout(name, file):
    source = (power / file).read_text()
    return re.search(r'typedef struct\s*\{[^{}]*\}\s*' + name + ';', source).group()


with TemporaryDirectory() as folder:
    work = Path(folder)
    (work / 'spiffs').mkdir()
    (work / 'bms.h').write_text('#pragma once\n#include "battery_chemistry.h"\n#define BMS_CONFIG_VERSION 2\n' +
        layout('BMS_Config_t', 'bms.h') + '\nstruct BMS { static BMS_Config_t getDefaultConfig(uint8_t, BatteryChemistry_t); };\n')
    (work / 'power_management.h').write_text('#pragma once\nnamespace BQ24780SConst { using IadpGain=uint8_t; using IdchgGain=uint8_t; }\n' +
        layout('ChargingTimeWindow_t', 'power_management.h') + layout('Power_Config_t', 'power_management.h') +
        '\nstruct PowerManagement { static Power_Config_t getDefaultConfig(); };\n')
    for path in ['esp_log.h', 'esp_random.h', 'esp_spiffs.h', 'nvs.h', 'mbedtls/sha256.h', 'mbedtls/platform_util.h', 'freertos/FreeRTOS.h', 'freertos/semphr.h']:
        target = work / path
        target.parent.mkdir(exist_ok=True)
        target.write_text('#include "fake.h"\n')
    source = (main / 'config/config_webhook.cpp').read_text().replace('"/spiffs/', '"spiffs/')
    (work / 'webhook.cpp').write_text(source)
    args = ['-I/usr/include/cjson']
    if not Path('/usr/include/cjson/cJSON.h').exists():
        run(['apt-get', 'download', 'libcjson-dev', 'libcjson1'], cwd=work, check=True)
        for package in sorted(work.glob('libcjson*.deb')):
            run(['dpkg-deb', '-x', package, work], check=True)
        lib = next((work / 'usr/lib').glob('*/libcjson.so')).parent
        args = ['-Iusr/include/cjson', '-L' + str(lib), '-Wl,-rpath,' + str(lib)]
    run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread', '-I.', '-I' + str(root / 'tests/config'),
         '-I' + str(main), '-I' + str(main / 'config'), '-I' + str(main / 'notify'), *args,
         main / 'config/config_manager.cpp', 'webhook.cpp', main / 'notify/webhook_presets.cpp',
         root / 'tests/config/test_config.cpp', '-Wl,--wrap=rename', '-lcrypto', '-lcjson', '-lz', '-o', 'test'], cwd=work, check=True)
    run(['./test'], cwd=work, check=True)
