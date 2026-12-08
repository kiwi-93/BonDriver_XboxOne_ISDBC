#pragma once

#include "IBonDriver2.h"

class IBonDriver3 : public IBonDriver2 {
public:
    virtual const DWORD GetTotalDeviceNum(void) = 0;
    virtual const DWORD GetActiveDeviceNum(void) = 0;
    virtual const BOOL SetLnbPower(const BOOL bEnable) = 0;
};
