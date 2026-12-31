from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
src = here.parents[1] / 'main' / 'xiaomi'
miot = src / 'miot'
flags = ['-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
         '-I', src, '-I', miot, '-I', src.parent]
with tempfile.TemporaryDirectory() as tmp:
    objects = []
    for source in sorted(miot.glob('*.c')):
        if source.name == 'miot_port_esp32.c':
            continue
        obj = Path(tmp) / (source.stem + '.o')
        subprocess.run(['gcc', '-std=c11', *flags, '-c', source, '-o', obj], check=True)
        objects.append(obj)
    exe = Path(tmp) / 'test_xiaomi'
    subprocess.run(['g++', '-std=c++17', *flags, here / 'test_xiaomi.cpp', *objects, '-o', exe], check=True)
    subprocess.run([exe], check=True)
