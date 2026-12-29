// Mock libkern/c++/IOObject.h for host tests
#ifndef MOCK_IOOBJECT_H
#define MOCK_IOOBJECT_H

#include "OSObject.h"

class IOObject : public OSObject {
public:
    virtual void retain() override { OSObject::retain(); }
    virtual void release() override { OSObject::release(); }
};

#endif
