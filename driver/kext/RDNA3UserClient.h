#ifndef RDNA3UserClient_h
#define RDNA3UserClient_h

#include <IOKit/IOUserClient.h>
#include "RDNA3Driver.h"

class RDNA3UserClient : public IOUserClient
{
    OSDeclareDefaultStructors(RDNA3UserClient)

public:
    virtual bool initWithTask(task_t owningTask, void* securityID, UInt32 type,
                              OSDictionary* properties) override;
    virtual bool start(IOService* provider) override;
    virtual void stop(IOService* provider) override;
    virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments* arguments,
                                    IOExternalMethodDispatch* dispatch, OSObject* target,
                                    void* reference) override;
    virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits* options,
                                         IOMemoryDescriptor** memory) override;

    RDNA3Driver* driver() const { return fDriver; }
    task_t task() const { return fTask; }

private:
    RDNA3Driver* fDriver = nullptr;
    task_t       fTask = nullptr;
};

#endif
