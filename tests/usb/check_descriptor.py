import re
import sys
from pathlib import Path


def descriptor(header, source, name):
    definitions = dict(re.findall(r'#define\s+(HID_PD_\w+)\s+(0x\w+)', header.read_text(encoding='utf-8')))
    text = re.sub(r'//[^\n]*', '', source.read_text(encoding='utf-8'))
    body = text.split(name + '[] = {', 1)[1].split('}', 1)[0]
    return bytes(int(definitions.get(t, t), 0) for t in map(str.strip, body.split(',')) if t)


legacy = Path(sys.argv[1])
current = Path(__file__).resolve().parents[2] / 'main' / 'usb'
expected = descriptor(legacy / 'ups_hid_service.h', legacy / 'ups_hid_service.cpp', 'ups_hid_report_descriptor')
actual = descriptor(current / 'ups_hid_service.h', current / 'ups_hid_descriptor.h', 'descriptor')
if not actual or expected != actual:
    raise SystemExit('UPS HID report descriptors differ')
print(f'UPS HID report descriptor: {len(actual)} identical bytes')
