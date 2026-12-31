#ifndef BMS_LFP_H
#define BMS_LFP_H

#include "bms.h"

class BMS_LFP : public BMS {
public:
    BMS_LFP(I2CInterface& i2c_interface, const BMS_Config_t& config)
        : BMS(i2c_interface, config) {}

    BatteryChemistry_t chemistry() const override { return CHEM_LFP; }

protected:
    float ocvToSoc(uint16_t cell_mv) const override;
    bool isFullChargeAnchor(const BMS_State& s, float cutoff_mA) const override;
    bool isEmptyAnchor(const BMS_State& s, float cutoff_mA) const override;
    float emptyAnchorSoc(const BMS_State& s) const override;
    void fuseSoc(BMS_State& s, float soc_coulomb, float q_max) override;
    bool fallbackWaitsForAnchor() const override { return true; }

    void updateTemporarySOH(BMS_State& bmsState) override {
        bmsState.temporary_soh = stats_.soh;
    }

    bool restSohLearningEnabled() const override { return false; }
    void resetAnchorTracking(bool reset_timing) override {
        last_anchor_ = ANCHOR_NONE;
        if (!reset_timing) return;
        taper_start_ms_ = 0;
        bottom_snap_done_ = false;
    }
    void onFullChargeAnchor(BMS_State& s) override;
    void onEmptyDischargeAnchor(BMS_State& s) override;

    bool balancingPermitted(const BMS_State& s) const override {
        return s.cell_voltage_max > 3400;
    }

private:

    mutable uint32_t taper_start_ms_ = 0;

    enum { ANCHOR_NONE = 0, ANCHOR_FULL = 1, ANCHOR_EMPTY = 2 };
    uint8_t last_anchor_ = ANCHOR_NONE;

    bool bottom_snap_done_ = false;

    void settleAnchorSoh(bool ending_at_full);
};

#endif
