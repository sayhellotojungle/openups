set -eu
cd "$(dirname "$0")/.."
mkdir -p temp
if ! bash tools/idf.sh "$@" >temp/build.log 2>&1; then
    grep -Ei 'error:|warning:|failed:|undefined reference|CMake Error|^ERROR|not found|overflowed' temp/build.log | cut -c1-260 | tail -100
    tail -8 temp/build.log | cut -c1-300
    exit 1
fi
grep -Ei 'warning:|error:|binary size|bytes .*free' temp/build.log | cut -c1-260 | tail -60
