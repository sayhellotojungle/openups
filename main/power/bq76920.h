#ifndef BQ76920_H
#define BQ76920_H

#include <stdint.h>
#include "i2c_interface.h"

#define BQ76920_ADDRESS         0x08
#define MAX_CELL_COUNT          5

#define DEFAULT_GAIN_MV_PER_LSB 0.380f
#define DEFAULT_OFFSET_MV       0

#define RSENSE_VALUE           0.005f

#define STATUS_REG_ADDR         0x00
#define CELL_BALANCE_REG_ADDR   0x01
#define SYS_CTRL1_REG_ADDR      0x04
#define SYS_CTRL2_REG_ADDR      0x05
#define PROTECT1_REG_ADDR       0x06
#define PROTECT2_REG_ADDR       0x07
#define PROTECT3_REG_ADDR       0x08
#define OV_TRIP_REG_ADDR        0x09
#define UV_TRIP_REG_ADDR        0x0A

#define STAT_CC_READY       (1 << 7)
#define STAT_DEVICE_XREADY  (1 << 5)
#define STAT_OVRD_ALERT     (1 << 4)
#define STAT_UV             (1 << 3)
#define STAT_OV             (1 << 2)
#define STAT_SCD            (1 << 1)
#define STAT_OCD            (1 << 0)

#define ADC_ENABLE_BIT          0x10
#define TEMP_SELECT_BIT         0x08
#define CC_ENABLE_BIT           0x40
#define CHARGE_ENABLE_BIT       0x01
#define DISCHARGE_ENABLE_BIT    0x02
#define LOAD_PRESENT_BIT        0x04

#define VOLTAGE_BASE_ADDR       0x0C
#define VOLTAGE_REG_STEP        2
#define VOLTAGE_HIGH_MASK       0x3F
#define VOLTAGE_ALL_ADDR        0x2A

#define CURRENT_REG_HIGH        0x32
#define CURRENT_REG_LOW         0x33

#define CURRENT_ZERO_DRIFT      1
#define CURRENT_SCALE_FACTOR    (8.44f / 5.0f)

#define TEMP_REG_HIGH           0x2C
#define TEMP_REG_LOW            0x2D
#define TEMP_HIGH_MASK          0x3F

#define CC_CFG_REG_ADDR         0x0B
#define GAIN_REG1_ADDR          0x50
#define GAIN_REG2_ADDR          0x59
#define OFFSET_REG_ADDR         0x51

#define BASE_GAIN_UV            365
#define GAIN_MASK1              0x0C
#define GAIN_MASK2              0xE0
#define GAIN_SHIFT1             1
#define GAIN_SHIFT2             5
#define UV_TO_MV_FACTOR         1000.0f

#define TEMP_TABLE_START        -10
#define TEMP_TABLE_END          95
#define TEMP_TABLE_SIZE         106

const uint16_t TEMP_LOOKUP_TABLE[] = {
    7373, 7310, 7246, 7179, 7110, 7040, 6967, 6893, 6816, 6738,
    6658, 6577, 6493, 6408, 6322, 6234, 6145, 6054, 5962, 5870,
    5776, 5681, 5586, 5489, 5393, 5295, 5198, 5100, 5002, 4903,
    4805, 4707, 4610, 4512, 4416, 4319, 4224, 4129, 4035, 3942,
    3849, 3758, 3668, 3579, 3491, 3405, 3320, 3236, 3154, 3073,
    2993, 2915, 2838, 2763, 2690, 2618, 2548, 2479, 2411, 2345,
    2281, 2218, 2157, 2098, 2039, 1983, 1927, 1873, 1821, 1770,
    1720, 1672, 1625, 1579, 1534, 1491, 1449, 1408, 1369, 1330,
    1293, 1256, 1221, 1187, 1154, 1121, 1090, 1060, 1030, 1001,
    974, 947, 921, 895, 871, 847, 824, 801, 779, 758,
    738, 718, 698, 680, 662, 644,
};

#define INVALID_TEMPERATURE     -99.0f

#define INIT_RETRY_COUNT        5
#define INIT_DELAY_MS           10
#define ADC_STABILIZE_DELAY_MS  100
#define CALIBRATION_RETRY_DELAY_MS 100
#define CALIBRATION_MIN_GAIN    0.30f
#define CALIBRATION_OFFSET_MIN  -50
#define CALIBRATION_OFFSET_MAX  50
#define CALIBRATION_GAIN_MIN    0.35f
#define CALIBRATION_GAIN_MAX    0.40f
#define DEFAULT_CALIBRATION_GAIN 0.381f
#define GAIN_ADJUSTMENT_FACTOR  1.0f

typedef enum {
    TEMP_SOURCE_INTERNAL = 0,
    TEMP_SOURCE_EXTERNAL = 1
} BMS_TempSource_t;

typedef enum {
    OCD_DELAY_8_MS    = 0,
    OCD_DELAY_20_MS   = 1,
    OCD_DELAY_40_MS   = 2,
    OCD_DELAY_80_MS   = 3,
    OCD_DELAY_160_MS  = 4,
    OCD_DELAY_320_MS  = 5,
    OCD_DELAY_640_MS  = 6,
    OCD_DELAY_1280_MS = 7
} BMS_OCDDelay_t;

typedef enum {
    SCD_DELAY_70_US  = 0,
    SCD_DELAY_100_US = 1,
    SCD_DELAY_200_US = 2,
    SCD_DELAY_400_US = 3
} BMS_SCDDelay_t;

typedef enum {
    OV_DELAY_1_S  = 0,
    OV_DELAY_2_S  = 1,
    OV_DELAY_4_S  = 2,
    OV_DELAY_8_S  = 3
} BMS_OVDelay_t;

typedef enum {
    UV_DELAY_1_S  = 0,
    UV_DELAY_4_S  = 1,
    UV_DELAY_8_S  = 2,
    UV_DELAY_16_S = 3
} BMS_UVDelay_t;

static constexpr float BQ76920_OCD_THRESH_HIGH[] = {17, 22, 28, 33, 39, 44, 50, 56, 61, 67, 72, 78, 83, 89, 94, 100};
static constexpr float BQ76920_OCD_THRESH_LOW[]  = {8, 11, 14, 17, 19, 22, 25, 28, 31, 33, 36, 39, 42, 44, 47, 50};

static constexpr float BQ76920_SCD_THRESH_HIGH[] = {44, 67, 89, 111, 133, 155, 178, 200};
static constexpr float BQ76920_SCD_THRESH_LOW[]  = {22, 33, 44, 56, 67, 78, 89, 100};

static constexpr uint16_t BQ76920_OCD_DELAY_MS[] = {8, 20, 40, 80, 160, 320, 640, 1280};

static constexpr uint16_t BQ76920_SCD_DELAY_US[] = {70, 100, 200, 400};

struct BQ76920Data {

    uint16_t cell_voltage[MAX_CELL_COUNT];

    int16_t current;

    float temperature;

    float gain;
    int8_t offset;

    bool chg_enabled;
    bool dsg_enabled;

    unsigned long last_update;

    uint8_t actual_cell_count;
};

struct BQ76920_InitConfig {
    uint8_t cell_count;
    uint16_t cell_ov_threshold;
    uint16_t cell_uv_threshold;
    BMS_OVDelay_t ov_delay;
    BMS_UVDelay_t uv_delay;
    uint16_t max_discharge_current;
    BMS_OCDDelay_t ocd_delay;
    uint16_t short_circuit_threshold;
    BMS_SCDDelay_t scd_delay;
    bool coulomb_counter_enabled;
};

class BQ76920 {
public:

    BQ76920();

    explicit BQ76920(I2CInterface& i2c_interface);

    bool begin();

    bool initializeChip(const BQ76920_InitConfig &config);

    bool updateConfiguration(const BQ76920_InitConfig &config);

    bool setOVThreshold(uint16_t voltage_mV);
    bool setUVThreshold(uint16_t voltage_mV);
    float getOVThreshold();
    float getUVThreshold();
    bool setOVUVDelay(BMS_OVDelay_t ovDelay, BMS_UVDelay_t uvDelay);

    bool getOCDProtection(float* threshold_mV, uint16_t* delay_ms);

    bool getSCDProtection(float* threshold_mV, uint16_t* delay_us);

    uint8_t getFaultStatus();
    bool clearFaults(uint8_t mask);

    bool setCellBalance(uint8_t cellMask);

    bool isLoadPresent();

    bool enterShipMode();

    void calibrateCurrentZero();
    void setCurrentZeroDrift(int16_t drift);

    bool readRegister(uint8_t reg, uint8_t *value);

    bool readRegisterWord(uint8_t reg, uint16_t *value);

    bool writeRegister(uint8_t reg, uint8_t value);

    uint8_t getDeviceAddress() const { return BQ76920_ADDRESS; }

    bool isConnected();

    bool readADCParams();

    uint16_t getCellVoltage_mV(uint8_t cell_idx);

    bool getCellVoltages_mV(uint16_t* voltages, uint8_t count);

    uint8_t getBalanceMaskForCell(uint8_t cell_idx);

    uint8_t getActualCellCount() const { return actual_cell_count; }

    void setMOS(uint8_t chg, uint8_t dsg);
    bool trySetMOS(uint8_t chg, uint8_t dsg);

    bool getMOS(bool& isCHG, bool& isDSG);

    int16_t getCurrent_mA();

    float getTempCelsius();

    uint16_t getTotalVoltage_mV();

    float getBqGain() const { return bq_gain; }

    int8_t getBqOffset() const { return bq_offset; }

    bool isCoulombCounterReady();

    bool clearCoulombCounterFlag();

    bool readCoulombCounterRaw(int16_t &rawValue);

    void printRegisters();

    bool readAllRegisters(uint8_t* values);

private:
    I2CInterface* i2c;
    float bq_gain;
    int8_t bq_offset;
    int16_t current_zero_drift;
    uint8_t actual_cell_count;

    bool last_connection_status_ = false;
    unsigned long last_connection_check_time_ = 0;

    uint8_t findClosestOCDThreshold(float target_mV, bool &rsnsBit);
    uint8_t findClosestSCDThreshold(float target_mV, bool &rsnsBit);

    bool setOCDSCDProtection(float ocd_threshold_mV, BMS_OCDDelay_t ocd_delay,
                             float scd_threshold_mV, BMS_SCDDelay_t scd_delay);

};

#endif
