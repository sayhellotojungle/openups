from pathlib import Path
import re
from subprocess import run
from tempfile import TemporaryDirectory

tests = Path(__file__).resolve().parent
main = tests.parents[1] / 'main'
power = main / 'power'


def extract(file, pattern):
    return re.search(pattern, (power / file).read_text(encoding='utf-8'), re.S | re.M).group()


def layout(file, name):
    return extract(file, r'typedef struct\s*\{[^{}]*\}\s*' + name + ';')


with TemporaryDirectory() as folder:
    work = Path(folder)
    for header in ['esp_log.h', 'esp_random.h', 'nvs.h', 'mbedtls/sha256.h', 'mbedtls/platform_util.h',
                   'freertos/FreeRTOS.h', 'freertos/semphr.h']:
        target = work / header
        target.parent.mkdir(exist_ok=True)
        target.write_text('#include "fake.h"\n')
    (work / 'bms.h').write_text('\n'.join([
        '#pragma once', '#include "battery_chemistry.h"', extract('bms.h', r'#define BMS_CONFIG_VERSION \d+'),
        layout('bms.h', 'BMS_Config_t'),
        'struct BMS { static BMS_Config_t getDefaultConfig(uint8_t, BatteryChemistry_t); };']))
    (work / 'power_management.h').write_text('\n'.join([
        '#pragma once', 'namespace BQ24780SConst {', extract('bq24780s.h', r'enum class IadpGain.*?};'),
        extract('bq24780s.h', r'enum class IdchgGain.*?};'), '}',
        layout('power_management.h', 'ChargingTimeWindow_t'), layout('power_management.h', 'Power_Config_t'),
        'struct PowerManagement { static Power_Config_t getDefaultConfig(); };']))
    (work / 'defaults.cpp').write_text('\n'.join([
        '#include "config_manager.h"', extract('bms.cpp', r'static const ChemistryLimits CHEM_LIMITS_NCM.*?^};'),
        extract('bms.cpp', r'static const ChemistryLimits CHEM_LIMITS_LFP.*?^};'),
        extract('bms.cpp', r'const ChemistryLimits& getChemistryLimits\(.*?^}'),
        extract('bms.cpp', r'BMS_Config_t BMS::getDefaultConfig\(.*?^}'),
        extract('power_management.cpp', r'Power_Config_t PowerManagement::getDefaultConfig\(.*?^}')]))
    run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread', '-I.', '-I' + str(tests),
         '-I' + str(main), '-I' + str(main / 'config'), '-I' + str(main / 'notify'),
         main / 'config/config_manager.cpp', 'defaults.cpp', tests / 'test_validation.cpp',
         '-lcrypto', '-o', 'validation'], cwd=work, check=True)
    run(['./validation'], cwd=work, check=True)
