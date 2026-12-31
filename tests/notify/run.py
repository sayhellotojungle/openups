from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

here = Path(__file__).resolve().parent
root = here.parents[1]
src = root / 'main' / 'notify'
with TemporaryDirectory() as folder:
    work = Path(folder)
    for path in ['esp_crt_bundle.h', 'esp_heap_caps.h', 'esp_netif.h', 'mqtt_client.h',
                 'runtime.h', 'config_manager.h', 'mbedtls/ssl.h', 'esp_http_client.h',
                 'freertos/FreeRTOS.h', 'freertos/queue.h', 'freertos/semphr.h', 'freertos/task.h']:
        target = work / path
        target.parent.mkdir(exist_ok=True)
        target.write_text('#include "fake.h"\n', encoding='utf-8')
    flags = ['-I/usr/include/cjson']
    if not Path('/usr/include/cjson/cJSON.h').exists():
        run(['apt-get', 'download', 'libcjson-dev', 'libcjson1'], cwd=work, check=True)
        for package in sorted(work.glob('libcjson*.deb')):
            run(['dpkg-deb', '-x', package, work], check=True)
        lib = str(next((work / 'usr/lib').glob('*/libcjson.so')).parent)
        flags = ['-Iusr/include/cjson', '-L' + lib, '-Wl,-rpath,' + lib]
    run(['g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread', '-I.',
         '-I' + str(here), '-I' + str(src), '-I' + str(root / 'main'), *flags,
         *sorted(src.glob('*.cpp')), here / 'test_notify.cpp', '-lcjson', '-o', 'test'], cwd=work, check=True)
    run(['./test'], cwd=work, check=True, timeout=15)
