set -eu
cd "$(dirname "$0")/.."
export IDF_TOOLS_PATH="${IDF_TOOLS_PATH:-$HOME/.cache/esphome/idf}"
export IDF_PATH="${IDF_PATH:-$IDF_TOOLS_PATH/frameworks/5.5.6}"
export IDF_PYTHON_ENV_PATH="${IDF_PYTHON_ENV_PATH:-$IDF_TOOLS_PATH/penvs/5.5.6}"
export PATH="$IDF_PYTHON_ENV_PATH/bin:$IDF_PATH/tools:$IDF_TOOLS_PATH/tools/ninja/1.12.1:$IDF_TOOLS_PATH/tools/xtensa-esp-elf/esp-14.2.0_20260121/xtensa-esp-elf/bin:$PATH"
export IDF_PYTHON_CHECK_CONSTRAINTS=no
export IDF_COMPONENT_MANAGER=1
export ESP_ROM_ELF_DIR="${ESP_ROM_ELF_DIR:-$IDF_TOOLS_PATH/tools/esp-rom-elfs/20260528}"
exec python "$IDF_PATH/tools/idf.py" -B "${UPS_BUILD_DIR:-$HOME/newups-idf-build}" "$@"
