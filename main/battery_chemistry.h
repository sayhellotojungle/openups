#ifndef BATTERY_CHEMISTRY_H
#define BATTERY_CHEMISTRY_H

#include <stdint.h>

typedef enum : uint8_t {
    CHEM_NCM = 0,
    CHEM_LFP = 1,
} BatteryChemistry_t;

typedef struct {

    uint16_t valid_cell_min_mV;
    uint16_t valid_cell_max_mV;

    uint16_t ov_range_min_mV,  ov_range_max_mV;
    uint16_t ov_rec_min_mV,    ov_rec_max_mV;
    uint16_t uv_range_min_mV,  uv_range_max_mV;
    uint16_t uv_rec_min_mV,    uv_rec_max_mV;

    uint16_t recommended_ov_mV;
    uint16_t recommended_ov_rec_mV;
    uint16_t recommended_uv_mV;
    uint16_t recommended_uv_rec_mV;
    uint16_t recommended_charge_cell_mV;
    uint16_t nominal_cell_mV;

    int16_t  burst_min_delta_mA;
    const char* name;
} ChemistryLimits;

const ChemistryLimits& getChemistryLimits(BatteryChemistry_t chem);

#endif
