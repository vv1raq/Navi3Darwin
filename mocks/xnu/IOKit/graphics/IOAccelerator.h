#pragma once
// Minimal mock for IOAccelerator (real class is in IOGraphicsFamily).
// TODO: keep in sync with the subset of API used by RDNA3Accelerator.
// Real header (KDK): IOKit/graphics/IOAccelerator.h
#include "../IOService.h"

class IOAccelerator : public IOService {
public:
    using IOService::init;
    virtual bool start(IOService* provider) override { return IOService::start(provider); }
    virtual void stop(IOService* provider) override { IOService::stop(provider); }
};
