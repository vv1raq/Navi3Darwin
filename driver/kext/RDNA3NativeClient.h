#ifndef RDNA3NativeClient_h
#define RDNA3NativeClient_h

#include <IOKit/IOUserClient.h>
#include "RDNA3Driver.h"
#include "rdna3_n48n.h"

// The 'N48N' user client RADV opens (see driver/native/rdna3_n48n.h).
class RDNA3NativeClient : public IOUserClient
{
    OSDeclareDefaultStructors(RDNA3NativeClient)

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

private:
    RDNA3Driver*  fDriver = nullptr;
    rdna3_n48n_t* fSrv = nullptr;
    task_t        fTask = nullptr;
};

#endif
