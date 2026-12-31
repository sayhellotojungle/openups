#ifndef I18N_STRINGS_ZH_H
#define I18N_STRINGS_ZH_H

#include "i18n.h"

static const char s_zh_0[] = "已启用";
static const char s_zh_1[] = "已禁用";

static const char s_zh_2[] = "[%d月%d日 %02d:%02d]";

static const char s_zh_3[] = "BMS模块掉线，进入危急状态";
static const char s_zh_4[] = "电源芯片BQ24780S掉线，进入危急状态";
static const char s_zh_5[] = "BMS故障(%d)，进入危急状态";
static const char s_zh_6[] = "系统进入危急状态";
static const char s_zh_7[] = "电源故障(%d)，进入警告状态";
static const char s_zh_8[] = "过流保护触发，进入警告状态";
static const char s_zh_9[] = "过温保护触发，进入警告状态";
static const char s_zh_10[] = "BQ24780S寄存器配置不一致，进入警告状态";
static const char s_zh_11[] = "BQ76920寄存器配置不一致，进入警告状态";
static const char s_zh_12[] = "系统进入警告状态";

static const char s_zh_13[] = "BMS过温保护：关闭充放电";
static const char s_zh_14[] = "BMS过压保护：关闭充电";
static const char s_zh_15[] = "BMS欠压保护：关闭放电";
static const char s_zh_16[] = "BMS过流保护：关闭充放电";
static const char s_zh_17[] = "BMS短路保护：紧急关机";
static const char s_zh_18[] = "BMS芯片错误";
static const char s_zh_19[] = "BMS被动关机：关闭充放电";
static const char s_zh_20[] = "BMS未知故障(%d)";

static const char s_zh_21[] = "不一致:寄存器=%dmA,配置=%dmA";
static const char s_zh_22[] = "不一致:寄存器=%dmV,配置=%dmV";

static const char s_zh_23[] = "电池数据已重置 (SOH/循环/均衡)";

static const char s_zh_24[] = "正在充电，SOC:%.1f%%，充电电流：%dmA，充电电压：%dmV";
static const char s_zh_25[] = "充电已停止，SOC:%.1f%%";
static const char s_zh_26[] = "电池均衡启动，SOC:%.1f%%，均衡电芯：%s";
static const char s_zh_27[] = "电池均衡停止，SOC:%.1f%%";

static const char s_zh_28[] = "电池电量";
static const char s_zh_29[] = "电池健康度";
static const char s_zh_30[] = "电池电压";
static const char s_zh_31[] = "电池电流";
static const char s_zh_32[] = "电池温度";
static const char s_zh_33[] = "电池剩余容量";
static const char s_zh_34[] = "电池循环次数";
static const char s_zh_35[] = "系统自消耗电流";
static const char s_zh_36[] = "电芯%d电压";
static const char s_zh_37[] = "电芯最低电压";
static const char s_zh_38[] = "电芯最高电压";
static const char s_zh_39[] = "电芯平均电压";
static const char s_zh_40[] = "输入电压";
static const char s_zh_41[] = "输入电流";
static const char s_zh_42[] = "输出功率";
static const char s_zh_43[] = "电池电压(adc)";
static const char s_zh_44[] = "电池电流(adc)";
static const char s_zh_45[] = "AC电源";
static const char s_zh_46[] = "充电器使能";
static const char s_zh_47[] = "均衡状态";
static const char s_zh_48[] = "WiFi连接";
static const char s_zh_49[] = "BMS故障";
static const char s_zh_50[] = "电源故障";
static const char s_zh_51[] = "紧急关机";
static const char s_zh_52[] = "过流保护";
static const char s_zh_53[] = "过温保护";
static const char s_zh_54[] = "短路保护";
static const char s_zh_55[] = "系统运行时间";
static const char s_zh_56[] = "板温";
static const char s_zh_57[] = "环境温度";
static const char s_zh_58[] = "SHTC3温度";
static const char s_zh_59[] = "SHTC3湿度";
static const char s_zh_60[] = "WiFi信号强度";
static const char s_zh_61[] = "固件版本";
static const char s_zh_62[] = "供电模式";
static const char s_zh_63[] = "整体状态";
static const char s_zh_64[] = "WiFi SSID";
static const char s_zh_65[] = "LED亮度";
static const char s_zh_66[] = "蜂鸣器音量";
static const char s_zh_67[] = "HID报告模式";
static const char s_zh_68[] = "电芯%d内阻";
static const char s_zh_69[] = "内阻采样次数";

static const char s_zh_70[] = "Webhook 模块未初始化";
static const char s_zh_71[] = "缺少请求体";
static const char s_zh_72[] = "JSON 解析失败";
static const char s_zh_73[] = "无效端点索引";
static const char s_zh_74[] = "配置验证失败";
static const char s_zh_75[] = "配置保存失败";
static const char s_zh_76[] = "Webhook 配置已保存";

static const char s_zh_77[] = "WiFi 未连接";
static const char s_zh_78[] = "端点未启用";
static const char s_zh_79[] = "Webhook 测试";
static const char s_zh_80[] = "这是一条 Webhook 测试消息，来自 ESP32-S3 UPS";

static const char s_zh_81[] = "%s 当前 %.1f 超过阈值 %.1f";
static const char s_zh_82[] = "%s 当前 %.1f 低于阈值 %.1f";
static const char s_zh_83[] = "%s 已恢复，当前 %.1f";
static const char s_zh_84[] = "%s 已恢复: %s";

static const char s_zh_85[] = "AC 已连接";
static const char s_zh_86[] = "AC 已断开";
static const char s_zh_87[] = "充电已开启";
static const char s_zh_88[] = "充电已关闭";
static const char s_zh_89[] = "BMS 故障";
static const char s_zh_90[] = "BMS 正常";
static const char s_zh_91[] = "电源故障";
static const char s_zh_92[] = "电源正常";
static const char s_zh_93[] = "初始化";
static const char s_zh_94[] = "正常";
static const char s_zh_95[] = "警告";
static const char s_zh_96[] = "严重";
static const char s_zh_97[] = "AC 供电";
static const char s_zh_98[] = "电池供电";
static const char s_zh_99[] = "混合供电";
static const char s_zh_100[] = "充电中";
static const char s_zh_101[] = "紧急关机";
static const char s_zh_102[] = "均衡中";
static const char s_zh_103[] = "均衡停止";
static const char s_zh_104[] = "未知";

static const char s_zh_105[] = "连接";
static const char s_zh_106[] = "断开";

static const char s_zh_107[] = "配置版本不匹配";
static const char s_zh_108[] = "端点数量超限";
static const char s_zh_109[] = "端点 %u URL 不能为空";
static const char s_zh_110[] = "端点 %u 请求方式无效";
static const char s_zh_111[] = "端点 %u 冷却时间不能小于 10 秒";
static const char s_zh_112[] = "端点 %u 触发器数量超限";
static const char s_zh_113[] = "端点 %u 触发器类型无效";
static const char s_zh_114[] = "端点 %u 比较运算符无效";
static const char s_zh_115[] = "端点 %u 值触发只能用大于/小于";
static const char s_zh_116[] = "端点 %u 状态触发只能用等于/变化/不等于";
static const char s_zh_117[] = "端点 %u 监测值无效";
static const char s_zh_118[] = "端点 %u 监测状态无效";
static const char s_zh_119[] = "端点 %u 告警级别无效";

static const char s_zh_120[] = "低电量提醒";
static const char s_zh_121[] = "电量严重不足";
static const char s_zh_122[] = "电池老化提醒";
static const char s_zh_123[] = "电池严重老化";
static const char s_zh_124[] = "电池高温提醒";
static const char s_zh_125[] = "电池高温严重";
static const char s_zh_126[] = "电池低温提醒";
static const char s_zh_127[] = "电池低温严重";
static const char s_zh_128[] = "板温提醒";
static const char s_zh_129[] = "板温严重";
static const char s_zh_130[] = "放电过流提醒";
static const char s_zh_131[] = "放电过流严重";
static const char s_zh_132[] = "充电过流提醒";
static const char s_zh_133[] = "充电过流严重";
static const char s_zh_134[] = "输入欠压提醒";
static const char s_zh_135[] = "输入欠压严重";
static const char s_zh_136[] = "输入过压提醒";
static const char s_zh_137[] = "输入过压严重";
static const char s_zh_138[] = "电池过压提醒";
static const char s_zh_139[] = "电池过压严重";
static const char s_zh_140[] = "电池欠压提醒";
static const char s_zh_141[] = "电池欠压严重";
static const char s_zh_142[] = "市电中断";
static const char s_zh_143[] = "市电恢复";
static const char s_zh_144[] = "任意 BMS 故障";
static const char s_zh_145[] = "任意电源故障";
static const char s_zh_146[] = "紧急关机";
static const char s_zh_147[] = "系统严重状态";
static const char s_zh_148[] = "系统警告状态";
static const char s_zh_149[] = "电源模式切换";
static const char s_zh_150[] = "充电器状态变化";
static const char s_zh_151[] = "均衡开始";

static const char s_zh_152[] = "过压";
static const char s_zh_153[] = "欠压";
static const char s_zh_154[] = "过流";
static const char s_zh_155[] = "短路";
static const char s_zh_156[] = "过温";
static const char s_zh_157[] = "芯片错误";
static const char s_zh_158[] = "被动关机";
static const char s_zh_159[] = "芯片错误";
static const char s_zh_160[] = "过流";
static const char s_zh_161[] = "过温";
static const char s_zh_162[] = "输入过压";
static const char s_zh_163[] = "输入欠压";
static const char s_zh_164[] = "电池过压";
static const char s_zh_165[] = "电池欠压";
static const char s_zh_166[] = "短路";
static const char s_zh_167[] = "充电超时";
static const char s_zh_168[] = "I2C通信错误";

static const char s_zh_169[] = "配置已保存";
static const char s_zh_170[] = "电池类型已切换，电池数据已重置";
static const char s_zh_171[] = "配置已保存并生效";

static const char s_zh_172[] = "测试消息已入队，等待发送结果";
static const char s_zh_173[] = "测试队列已满，请稍后重试";

static const char s_zh_174[] = "端点 %u URL 缺少 http(s):// 前缀";

const char* const I18n::strings_zh_[] = {
    s_zh_0,  s_zh_1,  s_zh_2,  s_zh_3,  s_zh_4,  s_zh_5,  s_zh_6,  s_zh_7,
    s_zh_8,  s_zh_9,  s_zh_10, s_zh_11, s_zh_12, s_zh_13, s_zh_14, s_zh_15,
    s_zh_16, s_zh_17, s_zh_18, s_zh_19, s_zh_20, s_zh_21, s_zh_22, s_zh_23,
    s_zh_24, s_zh_25, s_zh_26, s_zh_27, s_zh_28, s_zh_29, s_zh_30, s_zh_31,
    s_zh_32, s_zh_33, s_zh_34, s_zh_35, s_zh_36, s_zh_37, s_zh_38, s_zh_39,
    s_zh_40, s_zh_41, s_zh_42, s_zh_43, s_zh_44, s_zh_45, s_zh_46, s_zh_47,
    s_zh_48, s_zh_49, s_zh_50, s_zh_51, s_zh_52, s_zh_53, s_zh_54, s_zh_55,
    s_zh_56, s_zh_57, s_zh_58, s_zh_59, s_zh_60, s_zh_61, s_zh_62, s_zh_63,
    s_zh_64, s_zh_65, s_zh_66, s_zh_67, s_zh_68, s_zh_69,
    s_zh_70, s_zh_71, s_zh_72, s_zh_73, s_zh_74, s_zh_75, s_zh_76, s_zh_77,
    s_zh_78, s_zh_79, s_zh_80, s_zh_81, s_zh_82, s_zh_83, s_zh_84, s_zh_85,
    s_zh_86, s_zh_87, s_zh_88, s_zh_89, s_zh_90, s_zh_91, s_zh_92, s_zh_93,
    s_zh_94, s_zh_95, s_zh_96, s_zh_97, s_zh_98, s_zh_99, s_zh_100, s_zh_101,
    s_zh_102, s_zh_103, s_zh_104, s_zh_105, s_zh_106, s_zh_107, s_zh_108, s_zh_109,
    s_zh_110, s_zh_111, s_zh_112, s_zh_113, s_zh_114, s_zh_115, s_zh_116, s_zh_117,
    s_zh_118, s_zh_119, s_zh_120, s_zh_121, s_zh_122, s_zh_123, s_zh_124, s_zh_125,
    s_zh_126, s_zh_127, s_zh_128, s_zh_129, s_zh_130, s_zh_131, s_zh_132, s_zh_133,
    s_zh_134, s_zh_135, s_zh_136, s_zh_137, s_zh_138, s_zh_139, s_zh_140, s_zh_141,
    s_zh_142, s_zh_143, s_zh_144, s_zh_145, s_zh_146, s_zh_147, s_zh_148, s_zh_149,
    s_zh_150, s_zh_151, s_zh_152, s_zh_153, s_zh_154, s_zh_155, s_zh_156, s_zh_157,
    s_zh_158, s_zh_159, s_zh_160, s_zh_161, s_zh_162, s_zh_163, s_zh_164, s_zh_165,
    s_zh_166, s_zh_167, s_zh_168,
    s_zh_169, s_zh_170, s_zh_171,
    s_zh_172, s_zh_173, s_zh_174,
};

#endif
