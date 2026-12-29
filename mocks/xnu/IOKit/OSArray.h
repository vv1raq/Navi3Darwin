// Mock IOKit/OSArray.h for host tests
#ifndef MOCK_OSARRAY_H
#define MOCK_OSARRAY_H

#include <libkern/c++/OSObject.h>

class OSArray : public OSObject {
public:
    static OSArray *withCapacity(unsigned int capacity) { (void)capacity; return new OSArray(); }
    virtual bool setObject(OSObject *object) { (void)object; return true; }
    virtual unsigned int getCount(void) const { return 0; }
    virtual OSObject *getObject(unsigned int index) const { (void)index; return nullptr; }
};

#endif
