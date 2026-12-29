// Mock IOKit/IORegistryEntry.h for host tests
#ifndef MOCK_IOREGISTRYENTRY_H
#define MOCK_IOREGISTRYENTRY_H

#include <IOKit/IOTypes.h>
#include <IOKit/IOService.h>
#include <IOKit/OSArray.h>

class IORegistryEntry : public IOService {
public:
    virtual OSString *getNameInPlane(const char *plane) { (void)plane; return nullptr; }
    virtual IORegistryEntry *getParentEntry(const char *plane) { (void)plane; return nullptr; }
    virtual IORegistryEntry *getChildEntry(const char *plane, unsigned int index) { (void)plane; (void)index; return nullptr; }
    virtual unsigned int getChildEntryCount(const char *plane) { (void)plane; return 0; }
    virtual OSObject *getProperty(const char *name) { (void)name; return nullptr; }
    virtual bool setProperty(const char *name, OSObject *newValue) { (void)name; (void)newValue; return false; }
    virtual bool setProperty(const char *name, const void *newValue, unsigned int length) { (void)name; (void)newValue; (void)length; return false; }
    virtual OSObject *copyProperty(const char *name) { (void)name; return nullptr; }
    virtual OSData *copyPropertyAsData(const char *name) { (void)name; return nullptr; }
    virtual OSObject *copyProperty(const char *name, OSObject **newValue) { (void)name; (void)newValue; return nullptr; }
    virtual OSArray *getChildEntries(const char *plane) { (void)plane; return nullptr; }
    virtual OSArray *getParentEntries(const char *plane) { (void)plane; return nullptr; }
    virtual IORegistryEntry *getRegistryEntryRoot(void) { return nullptr; }
    virtual IORegistryEntry *getRegistryEntryRoot(void) const { return nullptr; }
};

#endif
