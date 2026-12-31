import hashlib
import json
import os
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

if not __debug__:
    raise RuntimeError('Release checks require Python assertions enabled')
root = Path(__file__).resolve().parents[1]
build = Path(os.environ.get('UPS_BUILD_DIR', Path.home() / 'newups-idf-build')).resolve()
env = Path(os.environ.get('IDF_TOOLS_PATH', Path.home() / '.cache/esphome/idf'))
python = env / 'penvs/5.5.6/bin/python'
tool = [python, '-m', 'esptool', '--chip', 'esp32s3']
files = json.loads((build / 'flasher_args.json').read_text())
images = files['flash_files']
assert images == {'0x0': 'bootloader/bootloader.bin', '0x8000': 'partition_table/partition-table.bin',
                  '0xe000': 'ota_data_initial.bin', '0x10000': 'openups.bin'}
legacy = root.parent / 'ups-control-esp32/firmware/sketch_jan14a.ino'
old = Path(str(legacy) + '.bin').stat().st_size
assert (build / images['0x8000']).read_bytes() == Path(str(legacy) + '.partitions.bin').read_bytes()
app = (build / images['0x10000']).read_bytes()
assert len(app) <= 0x480000 and app[0] == 0xe9 and app[12:14] == b'\x09\x00'
tag = b'SIG:OPENUPS-ESP32S3:VER:2.0.0\x00'
assert tag in app[:8192] and app[48:54] == b'2.0.0\x00' and app[80:88] == b'openups\x00'
for image in [images['0x0'], images['0x10000']]:
    binary = (build / image).read_bytes()
    assert binary[23] == 1 and hashlib.sha256(binary[:-32]).digest() == binary[-32:]
    report = run(tool + ['image_info', '--version', '2', image], cwd=build, check=True, text=True, capture_output=True).stdout
    assert report.count('(valid)') >= 2 and 'ESP32S3' in report, report
    print(image, len(binary), 'checksum and image digest valid')
out = root / 'release'
out.mkdir(exist_ok=True)
with TemporaryDirectory() as tmp:
    factory = Path(tmp) / 'factory.bin'
    args = [v for off, name in sorted(images.items(), key=lambda item: int(item[0], 16)) for v in (off, name)]
    run(tool + ['merge_bin', '-o', factory, *files['write_flash_args'], *args], cwd=build, check=True)
    merged = factory.read_bytes()
    for off, name in images.items():
        image = (build / name).read_bytes()
        start = int(off, 16)
        assert merged[start:start+len(image)] == image
    hashes = []
    for kind, data in [('ota', app), ('factory-0x0', merged)]:
        dest = out / f'openups-2.0.0-{kind}.bin'
        dest.write_bytes(data)
        hashes.append(f'{hashlib.sha256(data).hexdigest()}  {dest.name}\n')
    (out / 'SHA256SUMS').write_text(''.join(hashes))
print('OTA tag offset', app.index(tag), 'old', old, 'new', len(app), 'smaller %.2f%%' % (100-100*len(app)/old))
