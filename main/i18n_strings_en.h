#ifndef I18N_STRINGS_EN_H
#define I18N_STRINGS_EN_H

#include "i18n.h"

static const char s_en_0[] = "Enabled";
static const char s_en_1[] = "Disabled";

static const char s_en_2[] = "[%02d/%02d %02d:%02d]";

static const char s_en_3[] = "BMS offline, entering CRITICAL";
static const char s_en_4[] = "BQ24780S offline, entering CRITICAL";
static const char s_en_5[] = "BMS fault(%d), entering CRITICAL";
static const char s_en_6[] = "System entering CRITICAL";
static const char s_en_7[] = "Power fault(%d), entering WARNING";
static const char s_en_8[] = "Over-current triggered, entering WARNING";
static const char s_en_9[] = "Over-temp triggered, entering WARNING";
static const char s_en_10[] = "BQ24780S register mismatch, entering WARNING";
static const char s_en_11[] = "BQ76920 register mismatch, entering WARNING";
static const char s_en_12[] = "System entering WARNING";

static const char s_en_13[] = "BMS over-temp: disable charge/discharge";
static const char s_en_14[] = "BMS over-voltage: disable charge";
static const char s_en_15[] = "BMS under-voltage: disable discharge";
static const char s_en_16[] = "BMS over-current: disable charge/discharge";
static const char s_en_17[] = "BMS short-circuit: emergency shutdown";
static const char s_en_18[] = "BMS chip error";
static const char s_en_19[] = "BMS passive shutdown: disable charge/discharge";
static const char s_en_20[] = "BMS unknown fault(%d)";

static const char s_en_21[] = "mismatch: reg=%dmA, cfg=%dmA";
static const char s_en_22[] = "mismatch: reg=%dmV, cfg=%dmV";

static const char s_en_23[] = "Battery data reset (SOH/cycles/balancing)";

static const char s_en_24[] = "Charging, SOC:%.1f%%, current:%dmA, voltage:%dmV";
static const char s_en_25[] = "Charge stopped, SOC:%.1f%%";
static const char s_en_26[] = "Balancing started, SOC:%.1f%%, cells: %s";
static const char s_en_27[] = "Balancing stopped, SOC:%.1f%%";

static const char s_en_28[] = "Battery SOC";
static const char s_en_29[] = "Battery SOH";
static const char s_en_30[] = "Battery Voltage";
static const char s_en_31[] = "Battery Current";
static const char s_en_32[] = "Battery Temperature";
static const char s_en_33[] = "Battery Capacity Remaining";
static const char s_en_34[] = "Battery Cycle Count";
static const char s_en_35[] = "Self Consumption Current";
static const char s_en_36[] = "Cell %d Voltage";
static const char s_en_37[] = "Cell Min Voltage";
static const char s_en_38[] = "Cell Max Voltage";
static const char s_en_39[] = "Cell Avg Voltage";
static const char s_en_40[] = "Input Voltage";
static const char s_en_41[] = "Input Current";
static const char s_en_42[] = "Output Power";
static const char s_en_43[] = "Battery Voltage(adc)";
static const char s_en_44[] = "Battery Current(adc)";
static const char s_en_45[] = "AC Power";
static const char s_en_46[] = "Charger Enabled";
static const char s_en_47[] = "Balancing Active";
static const char s_en_48[] = "WiFi Connected";
static const char s_en_49[] = "BMS Fault";
static const char s_en_50[] = "Power Fault";
static const char s_en_51[] = "Emergency Shutdown";
static const char s_en_52[] = "Over Current Protection";
static const char s_en_53[] = "Over Temperature Protection";
static const char s_en_54[] = "Short Circuit Protection";
static const char s_en_55[] = "System Uptime";
static const char s_en_56[] = "Board Temperature";
static const char s_en_57[] = "Environment Temperature";
static const char s_en_58[] = "SHTC3 Temperature";
static const char s_en_59[] = "SHTC3 Humidity";
static const char s_en_60[] = "WiFi RSSI";
static const char s_en_61[] = "Firmware Version";
static const char s_en_62[] = "Power Mode";
static const char s_en_63[] = "Overall Status";
static const char s_en_64[] = "WiFi SSID";
static const char s_en_65[] = "LED Brightness";
static const char s_en_66[] = "Buzzer Volume";
static const char s_en_67[] = "HID Report Mode";
static const char s_en_68[] = "Cell %d Internal Resistance";
static const char s_en_69[] = "IR Sample Count";

static const char s_en_70[] = "Webhook module not initialized";
static const char s_en_71[] = "Missing request body";
static const char s_en_72[] = "JSON parse failed";
static const char s_en_73[] = "Invalid endpoint index";
static const char s_en_74[] = "Config validation failed";
static const char s_en_75[] = "Config save failed";
static const char s_en_76[] = "Webhook config saved";

static const char s_en_77[] = "WiFi not connected";
static const char s_en_78[] = "Endpoint disabled";
static const char s_en_79[] = "Webhook test";
static const char s_en_80[] = "This is a Webhook test message from ESP32-S3 UPS";

static const char s_en_81[] = "%s current %.1f exceeds threshold %.1f";
static const char s_en_82[] = "%s current %.1f below threshold %.1f";
static const char s_en_83[] = "%s recovered, current %.1f";
static const char s_en_84[] = "%s recovered: %s";

static const char s_en_85[] = "AC connected";
static const char s_en_86[] = "AC disconnected";
static const char s_en_87[] = "Charging on";
static const char s_en_88[] = "Charging off";
static const char s_en_89[] = "BMS fault";
static const char s_en_90[] = "BMS normal";
static const char s_en_91[] = "Power fault";
static const char s_en_92[] = "Power normal";
static const char s_en_93[] = "Init";
static const char s_en_94[] = "Normal";
static const char s_en_95[] = "Warning";
static const char s_en_96[] = "Critical";
static const char s_en_97[] = "AC power";
static const char s_en_98[] = "Battery power";
static const char s_en_99[] = "Hybrid power";
static const char s_en_100[] = "Charging";
static const char s_en_101[] = "Emergency shutdown";
static const char s_en_102[] = "Balancing";
static const char s_en_103[] = "Balancing stopped";
static const char s_en_104[] = "Unknown";

static const char s_en_105[] = "connected";
static const char s_en_106[] = "disconnected";

static const char s_en_107[] = "Config version mismatch";
static const char s_en_108[] = "Too many endpoints";
static const char s_en_109[] = "Endpoint %u URL cannot be empty";
static const char s_en_110[] = "Endpoint %u invalid method";
static const char s_en_111[] = "Endpoint %u cooldown cannot be less than 10s";
static const char s_en_112[] = "Endpoint %u too many triggers";
static const char s_en_113[] = "Endpoint %u invalid trigger type";
static const char s_en_114[] = "Endpoint %u invalid compare op";
static const char s_en_115[] = "Endpoint %u value trigger only supports GT/LT";
static const char s_en_116[] = "Endpoint %u state trigger only supports EQ/CHANGE/NE";
static const char s_en_117[] = "Endpoint %u invalid value source";
static const char s_en_118[] = "Endpoint %u invalid state source";
static const char s_en_119[] = "Endpoint %u invalid alert level";

static const char s_en_120[] = "Low battery";
static const char s_en_121[] = "Battery critically low";
static const char s_en_122[] = "Battery aging";
static const char s_en_123[] = "Battery severely degraded";
static const char s_en_124[] = "Battery high temperature";
static const char s_en_125[] = "Battery over-temperature";
static const char s_en_126[] = "Battery low temperature";
static const char s_en_127[] = "Battery critically cold";
static const char s_en_128[] = "Board high temperature";
static const char s_en_129[] = "Board over-temperature";
static const char s_en_130[] = "Discharge over-current";
static const char s_en_131[] = "Discharge over-current critical";
static const char s_en_132[] = "Charge over-current";
static const char s_en_133[] = "Charge over-current critical";
static const char s_en_134[] = "Input under-voltage";
static const char s_en_135[] = "Input under-voltage critical";
static const char s_en_136[] = "Input over-voltage";
static const char s_en_137[] = "Input over-voltage critical";
static const char s_en_138[] = "Battery over-voltage";
static const char s_en_139[] = "Battery over-voltage critical";
static const char s_en_140[] = "Battery under-voltage";
static const char s_en_141[] = "Battery under-voltage critical";
static const char s_en_142[] = "AC power lost";
static const char s_en_143[] = "AC power restored";
static const char s_en_144[] = "Any BMS fault";
static const char s_en_145[] = "Any power fault";
static const char s_en_146[] = "Emergency shutdown";
static const char s_en_147[] = "System critical state";
static const char s_en_148[] = "System warning state";
static const char s_en_149[] = "Power mode changed";
static const char s_en_150[] = "Charger state changed";
static const char s_en_151[] = "Balancing started";

static const char s_en_152[] = "Over-voltage";
static const char s_en_153[] = "Under-voltage";
static const char s_en_154[] = "Over-current";
static const char s_en_155[] = "Short-circuit";
static const char s_en_156[] = "Over-temperature";
static const char s_en_157[] = "Chip error";
static const char s_en_158[] = "Passive shutdown";
static const char s_en_159[] = "Chip error";
static const char s_en_160[] = "Over-current";
static const char s_en_161[] = "Over-temperature";
static const char s_en_162[] = "Input over-voltage";
static const char s_en_163[] = "Input under-voltage";
static const char s_en_164[] = "Battery over-voltage";
static const char s_en_165[] = "Battery under-voltage";
static const char s_en_166[] = "Short-circuit";
static const char s_en_167[] = "Charge timeout";
static const char s_en_168[] = "I2C communication error";

static const char s_en_169[] = "Configuration saved successfully.";
static const char s_en_170[] = "Battery chemistry changed. Battery data reset.";
static const char s_en_171[] = "Configuration saved and applied successfully";

static const char s_en_172[] = "Test message queued, waiting for result";
static const char s_en_173[] = "Test queue is full, please retry later";

static const char s_en_174[] = "Endpoint %u URL missing http(s):// prefix";

const char* const I18n::strings_en_[] = {
    s_en_0,  s_en_1,  s_en_2,  s_en_3,  s_en_4,  s_en_5,  s_en_6,  s_en_7,
    s_en_8,  s_en_9,  s_en_10, s_en_11, s_en_12, s_en_13, s_en_14, s_en_15,
    s_en_16, s_en_17, s_en_18, s_en_19, s_en_20, s_en_21, s_en_22, s_en_23,
    s_en_24, s_en_25, s_en_26, s_en_27, s_en_28, s_en_29, s_en_30, s_en_31,
    s_en_32, s_en_33, s_en_34, s_en_35, s_en_36, s_en_37, s_en_38, s_en_39,
    s_en_40, s_en_41, s_en_42, s_en_43, s_en_44, s_en_45, s_en_46, s_en_47,
    s_en_48, s_en_49, s_en_50, s_en_51, s_en_52, s_en_53, s_en_54, s_en_55,
    s_en_56, s_en_57, s_en_58, s_en_59, s_en_60, s_en_61, s_en_62, s_en_63,
    s_en_64, s_en_65, s_en_66, s_en_67, s_en_68, s_en_69,
    s_en_70, s_en_71, s_en_72, s_en_73, s_en_74, s_en_75, s_en_76, s_en_77,
    s_en_78, s_en_79, s_en_80, s_en_81, s_en_82, s_en_83, s_en_84, s_en_85,
    s_en_86, s_en_87, s_en_88, s_en_89, s_en_90, s_en_91, s_en_92, s_en_93,
    s_en_94, s_en_95, s_en_96, s_en_97, s_en_98, s_en_99, s_en_100, s_en_101,
    s_en_102, s_en_103, s_en_104, s_en_105, s_en_106, s_en_107, s_en_108, s_en_109,
    s_en_110, s_en_111, s_en_112, s_en_113, s_en_114, s_en_115, s_en_116, s_en_117,
    s_en_118, s_en_119, s_en_120, s_en_121, s_en_122, s_en_123, s_en_124, s_en_125,
    s_en_126, s_en_127, s_en_128, s_en_129, s_en_130, s_en_131, s_en_132, s_en_133,
    s_en_134, s_en_135, s_en_136, s_en_137, s_en_138, s_en_139, s_en_140, s_en_141,
    s_en_142, s_en_143, s_en_144, s_en_145, s_en_146, s_en_147, s_en_148, s_en_149,
    s_en_150, s_en_151, s_en_152, s_en_153, s_en_154, s_en_155, s_en_156, s_en_157,
    s_en_158, s_en_159, s_en_160, s_en_161, s_en_162, s_en_163, s_en_164, s_en_165,
    s_en_166, s_en_167, s_en_168,
    s_en_169, s_en_170, s_en_171,
    s_en_172, s_en_173, s_en_174,
};

#endif
