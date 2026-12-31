from pathlib import Path
import sys
from subprocess import run
from tempfile import TemporaryDirectory

here = Path(__file__).resolve().parent
http = here.parents[1] / 'main/http'
headers = '''esp_http_server esp_timer data_structures config_manager event_bus event_types
i18n runtime system_management esp_system mbedtls/platform_util esp_ota_ops esp_app_format
esp_app_desc esp_image_format esp_heap_caps esp_random lwip/sockets mbedtls/constant_time'''
special = {
    # getpeername 由测试伪实现接管（重命名避免与 libc 声明冲突）
    'lwip/sockets.h': '#include <sys/socket.h>\n#include <netinet/in.h>\n'
                      'int ups_fake_getpeername(int, struct sockaddr*, socklen_t*);\n'
                      '#define getpeername ups_fake_getpeername\n',
    # 系统 mbedtls 2.16 无 constant_time.h，比对用平凡常量时间实现即可
    'mbedtls/constant_time.h':
        '#pragma once\n#include <stddef.h>\nstatic inline int mbedtls_ct_memcmp'
        '(const void* a, const void* b, size_t n) { const unsigned char* x = (const unsigned char*)a;'
        ' const unsigned char* y = (const unsigned char*)b; unsigned r = 0;'
        ' for (size_t i = 0; i < n; ++i) r |= (unsigned)(x[i] ^ y[i]); return (int)r; }\n',
}

with TemporaryDirectory() as folder:
    work = Path(folder)
    for name in headers.split():
        path = work / (name + '.h')
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(special.get(name + '.h', '#include "fake.h"\n'), encoding='utf-8')
    flags = ['-I/usr/include/cjson']
    libs = ['-lcjson']
    auth_flags = []
    if not Path('/usr/include/cjson/cJSON.h').exists():
        run(['apt-get', 'download', 'libcjson-dev', 'libcjson1'], cwd=work, check=True)
        for package in sorted(work.glob('libcjson*.deb')):
            run(['dpkg-deb', '-x', package, work], check=True)
        lib = next((work / 'usr/lib').glob('*/libcjson.so')).parent
        flags = ['-Iusr/include/cjson', '-L' + str(lib), '-Wl,-rpath,' + str(lib)]
    # auth.cpp 需要真实 sha256/base64：系统包缺失时解包 libmbedtls-dev 并静态链接
    if Path('/usr/include/mbedtls/sha256.h').exists():
        libs.append('-lmbedcrypto')
        version = Path('/usr/include/mbedtls/version.h')
        text = version.read_text() if version.exists() else ''
        # mbedtls 3.x 原生 int mbedtls_sha256；2.x 的 void 弃用版需映射到 _ret
        if 'MBEDTLS_VERSION_MAJOR  3' not in text and 'MBEDTLS_VERSION_MAJOR 3' not in text:
            auth_flags = ['-Dmbedtls_sha256(in,ilen,out,is384)=mbedtls_sha256_ret(in,ilen,out,0)',
                      '-DMBEDTLS_DEPRECATED_REMOVED']
    else:
        run(['apt-get', 'download', 'libmbedtls-dev'], cwd=work, check=True)
        for package in sorted(work.glob('libmbedtls-dev*.deb')):
            run(['dpkg-deb', '-x', package, work], check=True)
        flags.insert(0, '-Iusr/include')
        libs.append(str(next((work / 'usr/lib').glob('*/libmbedcrypto.a'))))
        # 固件按 mbedtls 3.x 语义用 int mbedtls_sha256(...)，2.28 里映射到同名等价的 _ret 版本
        auth_flags = ['-Dmbedtls_sha256(in,ilen,out,is384)=mbedtls_sha256_ret(in,ilen,out,0)',
                      '-DMBEDTLS_DEPRECATED_REMOVED']
    common = ['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-D_GLIBCXX_ASSERTIONS',
              '-I.', '-I' + str(here), '-I' + str(http), '-I' + str(http.parent), *flags]
    core = [http / 'web_server.cpp', http / 'ota.cpp', http / 'websocket.cpp']
    run([*common, *core, here / 'test_http.cpp', *libs, '-o', 'test_http'], cwd=work, check=True)
    run([*common, *auth_flags, *core, http / 'auth.cpp', here / 'test_auth.cpp', *libs, '-o', 'test_auth'],
        cwd=work, check=True)
    images = [Path(p).resolve() for p in sys.argv[1:]]
    run(['./test_http', *images], cwd=work, check=True, timeout=30)
    run(['./test_auth'], cwd=work, check=True, timeout=30)
