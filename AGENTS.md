# AGENTS.md

## 编译方法（Arduino，不是 PlatformIO）

- 项目不是 PlatformIO 工程，用 **Arduino** 编译。
- 源码工作目录：项目根目录（以下称 `<project>`）
- 编译目录（sketch）：`<sketchbook>/sketch_jan14a`
  - 编译前先把工作目录的文件同步过去：
    - `sketch_jan14a.ino`
    - `partitions.csv`
    - `src/` 整个目录（建议 robocopy /MIR）
- 编译命令（用 Arduino IDE 2.x 自带的 arduino-cli，无需另装）：

```powershell
& "<Arduino IDE 安装目录>/resources/app/lib/backend/resources/arduino-cli.exe" compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=default,FlashMode=qio,FlashSize=16M,PartitionScheme=custom,PSRAM=opi,USBMode=default" "<sketchbook>/sketch_jan14a"
```

### 开发板配置（ESP32S3 Dev Module，必须与下表一致）

| 选项 | 值 | FQBN 参数 |
| ---- | -- | --------- |
| 开发板 | ESP32S3 Dev Module | `esp32:esp32:esp32s3` |
| USB CDC On Boot | Disabled | `CDCOnBoot=default` |
| Flash Mode | QIO 80MHz | `FlashMode=qio` |
| Flash Size | 16MB | `FlashSize=16M` |
| Partition Scheme | Custom（使用项目根目录的 `partitions.csv`） | `PartitionScheme=custom` |
| PSRAM | OPI PSRAM | `PSRAM=opi` |
| USB Mode | USB-OTG | `USBMode=default` |

- ESP32 core 版本：`3.3.11`（位于 `%LOCALAPPDATA%\Arduino15\packages\esp32`，arduino-cli 默认数据目录即 Arduino15，与 IDE 共用）。
- 编译产物位置（实测）：命令行 arduino-cli 不加 `--build-path` 时输出在 `%LOCALAPPDATA%\arduino\sketches\<sketch路径哈希>\`（固件名 `sketch_jan14a.ino.bin`）；Arduino IDE 图形界面编译输出在 sketch 目录下 `build\esp32.esp32.esp32s3\`。OTA 前务必核对 bin 的时间戳晚于本次编译，防止误刷旧固件；建议编译显式加 `--build-path` 固定输出目录。
- 不要修改板级配置；改了分区/Flash 大小等选项会导致设备启动异常。
