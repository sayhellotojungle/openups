from pathlib import Path
import gzip

root = Path(__file__).resolve().parent
target = root.parent / 'main/http/ui_assets.h'
assets = [
    ('index.html', 'text/html', ['/', '/config', '/update']),
    ('app.css', 'text/css', ['/app.css']),
    ('app.js', 'application/javascript', ['/app.js']),
]


def build():
    lines = ['#pragma once', '#include <stddef.h>',
             'typedef struct UiAsset { const char *path, *mime; const unsigned char *data; size_t size; } UiAsset;']
    routes = []
    total = 0
    for filename, mime, paths in assets:
        raw = (root / filename).read_bytes().replace(b'\r\n', b'\n')
        packed = bytearray(gzip.compress(raw, compresslevel=9, mtime=0))
        packed[9] = 255
        assert gzip.decompress(packed) == raw
        total += len(packed)
        name = 'ui_' + filename.replace('.', '_')
        lines.append(f'static const unsigned char {name}[] = {{')
        for i in range(0, len(packed), 24):
            lines.append('    ' + ','.join(f'0x{x:02x}' for x in packed[i:i+24]) + ',')
        lines.append('};')
        for path in paths:
            routes.append(f'    {{"{path}", "{mime}; charset=utf-8", {name}, sizeof({name})}},')
            print(path, len(packed), 'gzip')
    lines.extend(['static const UiAsset ui_assets[] = {', *routes, '};', ''])
    target.parent.mkdir(parents=True, exist_ok=True)
    data = '\n'.join(lines).encode('ascii')
    if not target.exists() or target.read_bytes() != data:
        target.write_bytes(data)
    print('Unique bytes:', total)


if __name__ == '__main__':
    build()
