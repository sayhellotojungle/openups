#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

#include <Preferences.h>
#include "data_structures.h"
#include "webhook_types.h"
#include "bms.h"
#include "power_management.h"

// 统一配置提交结果：由 commitConfiguration 填写，调用方据此响应
struct ConfigCommitResult {
    bool success;                        // 提交是否成功（校验失败/持久化失败 = false）
    bool system_changed;                 // System 配置组实际发生变化
    bool bms_changed;                    // BMS 配置组实际发生变化
    bool power_changed;                  // Power 配置组实际发生变化
    bool wifi_changed;                   // WiFi SSID/密码变化（需网络重连）
    bool system_io_changed;              // LED/蜂鸣器/小米桥接变化
    bool hid_changed;                    // HID 配置变化
    bool mqtt_changed;                   // MQTT 连接参数变化（必须重启才生效）
    bool chemistry_changed;              // 电池化学类型变化（必须重启才生效）
    bool restart_required;               // 存在需重启才生效的变更（MQTT/化学类型）
    bool network_reconnect_required;     // WiFi 配置已热应用但会触发重连
    bool applied_immediately;            // 全部变更均已热应用，无需重启
    bool persistence_failed;             // 校验通过但 NVS 持久化失败
};

class ConfigManager {
public:
    ConfigManager();

    // 初始化（订阅事件等）
    void begin();

    // Configuration lifecycle - 支持强制重置参数
    bool loadConfiguration(bool forceReset = false);
    bool saveConfiguration();
    void resetConfiguration();
    
    // Reset specific configurations
    void resetWiFiConfig();  // 仅重置 WiFi 配置

    // 一致当前配置快照（临界区内整体拷贝，三组配置来自同一时刻）
    void snapshotConfigurations(Configuration& sys, BMS_Config_t& bms, Power_Config_t& power);

    // 统一提交：候选三组配置先全部校验（含交叉校验），全部通过后整体持久化，
    // 持久化成功后才更新运行时配置并发布配置事件；任一失败不修改运行时配置
    bool commitConfiguration(const Configuration& sys, const BMS_Config_t& bms,
                             const Power_Config_t& power, ConfigCommitResult& result);

    // 旧接口：内部转 commitConfiguration（始终持久化，immediate 参数保留兼容）
    bool updateSystemConfig(const Configuration& config, bool immediate = false);
    bool updateBMSConfig(const BMS_Config_t& config, bool immediate = false);
    bool updatePowerConfig(const Power_Config_t& config, bool immediate = false);

    // 交叉校验：充电电压 vs 串数×(OV-10mV)
    bool validateCrossConfig(const BMS_Config_t& bms, const Power_Config_t& power, bool strict);
    
    // Direct configuration access for manual updates
    Configuration* getSystemConfig() { return &systemConfig; }
    BMS_Config_t* getBMSConfig() { return &bmsConfig; }
    Power_Config_t* getPowerConfig() { return &powerConfig; }
    
    // 配置状态：true = 向导/修复模式（未完成配置）
    bool isConfigMode() const { return m_isConfigModeRequired; }

    // Webhook 配置 - SPIFFS 文件 /webhook_cfg.json (JSON 持久化)
    bool loadWebhookConfig(WebhookConfig_t& config);
    bool saveWebhookConfig(const WebhookConfig_t& config);
    void loadWebhookDefaults(WebhookConfig_t& config);
    bool validateWebhookConfig(const WebhookConfig_t& config, char* reason = nullptr);

    // Web 访问凭证 - 独立于 Configuration 结构体持久化（单独 NVS key），
    // 避免结构体尺寸变化导致旧固件升级后整体配置校验失败
    bool hasWebCredentials() const { return web_username_[0] != '\0' && web_password_[0] != '\0'; }
    const char* getWebUsername() const { return web_username_; }
    const char* getWebPassword() const { return web_password_; }
    // 密码 SHA-256 摘要（登录校验主路径；明文 key 仅为旧固件降级兼容保留）
    bool hasWebPasswordHash() const { return web_pass_sha_valid_; }
    const uint8_t* getWebPasswordHash() const { return web_pass_sha_; }
    bool setWebCredentials(const char* username, const char* password);
    void clearWebCredentials();
    // 计算 SHA-256（公开供 Web 层登录校验复用）
    static void sha256Digest(const char* input, uint8_t out[32]);

private:
    Preferences preferences;

    // 线程安全：配置写路径（web/MQTT 任务可并发触发）互斥；
    // 结构体整体替换用临界区 memcpy，避免跨任务撕裂读
    SemaphoreHandle_t configMutex;
    portMUX_TYPE configCsec;

    // NVS 读写互斥：所有对 preferences 成员的操作必须持锁；
    // 嵌套顺序恒为 configMutex -> nvsMutex，禁止反向嵌套
    SemaphoreHandle_t nvsMutex;

    // 提交流程整体串行化（快照→校验→持久化→运行时切换），
    // 防止并发提交导致 NVS 与运行时配置分叉；锁序 commitMutex -> configMutex / nvsMutex
    SemaphoreHandle_t commitMutex;

    struct SemGuard {
        SemaphoreHandle_t& sem;
        bool locked;
        SemGuard(SemaphoreHandle_t& s, TickType_t timeout)
            : sem(s), locked(s && xSemaphoreTakeRecursive(s, timeout) == pdTRUE) {}
        ~SemGuard() { if (locked) xSemaphoreGiveRecursive(sem); }
    };

    struct CfgLock {
        SemaphoreHandle_t& sem;
        bool locked;
        explicit CfgLock(SemaphoreHandle_t& s)
            : sem(s), locked(s && xSemaphoreTakeRecursive(s, pdMS_TO_TICKS(200)) == pdTRUE) {}
        ~CfgLock() { if (locked) xSemaphoreGiveRecursive(sem); }
    };

    struct NvsLock {
        SemaphoreHandle_t& sem;
        bool locked;
        explicit NvsLock(SemaphoreHandle_t& s)
            : sem(s), locked(s && xSemaphoreTakeRecursive(s, pdMS_TO_TICKS(500)) == pdTRUE) {}
        ~NvsLock() { if (locked) xSemaphoreGiveRecursive(sem); }
    };

    // Configuration data
    Configuration systemConfig;
    BMS_Config_t bmsConfig;
    Power_Config_t powerConfig;
    
    // 配置模式状态标志 - 由 loadConfiguration 确定
    bool m_isConfigModeRequired;

    // Web 访问凭证（用户名 1-32 字符，密码 8-64 字符）
    char web_username_[33];
    char web_password_[65];
    uint8_t web_pass_sha_[32];
    bool web_pass_sha_valid_;
    
    // Private helpers
    void loadDefaults();
    void loadSystemDefaults();
    void loadBMSDefaults();
    void loadPowerDefaults();
    
    // 内部重置方法 - 设置为安全保守值
    void resetToDefaults();
    
    bool validateSystemConfig(const Configuration& config);
    bool validateBMSConfig(const BMS_Config_t& config);
    bool validatePowerConfig(const Power_Config_t& config);
    
    // IP地址格式验证辅助函数
    bool isValidIPAddress(const char* ip);
    
    // 生成随机设备标识符 (4个字符: 0-9a-z)
    void generateDeviceIdentifier(char* identifier, size_t size);

    // 双版本整体配置：cfg_a / cfg_b 两个数据槽 + cfg_act 活动标记，
    // 每槽一个带序号与 CRC32 的完整配置镜像，写入后回读校验再切换活动标记
    struct ConfigPayload {
        Configuration sys;
        BMS_Config_t bms;
        Power_Config_t power;
    };
    struct ConfigBlobHeader {
        uint32_t magic;
        uint16_t fmt_version;
        uint16_t header_size;
        uint32_t seq;
        uint32_t payload_len;
        uint32_t crc32;
    };
    struct ConfigBlob {
        ConfigBlobHeader header;
        ConfigPayload payload;
    };

    // 写入新配置版本：非活动槽写入→回读校验→切换活动标记；
    // prevOut 收到切换前的活动镜像（存在且合法时），*hadPrev 标记其存在性
    bool persistVersioned(const Configuration& sys, const BMS_Config_t& bms,
                          const Power_Config_t& power,
                          ConfigPayload* prevOut, bool* hadPrev);
    // 读取活动槽镜像（备用槽回退），含结构校验，不含语义校验
    bool readCombinedBlob(ConfigBlob& blob, bool& fromBackup);

    // 向导/修复模式持久化标记（断电重启后仍进入配置模式）
    void setSetupPending();
    void clearSetupPending();
    bool isSetupPending();

    static uint32_t crc32Calc(const uint8_t* data, size_t len);
    static bool blobStructOk(const ConfigBlob& blob);

    // 事件回调
    static void onConfigChangeRequest(EventType type, void* param);
};

#endif
