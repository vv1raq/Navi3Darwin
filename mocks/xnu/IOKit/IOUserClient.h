#pragma once
#include "../mach/mach_types.h"
#include "IOService.h"
#include "IOMemoryDescriptor.h"

struct IOExternalMethodArguments {
    uint32_t version;
    uint32_t selector;
    uint32_t asyncWakePort;
    uint64_t* asyncReference;
    uint32_t asyncReferenceCount;
    const uint64_t* scalarInput;
    uint32_t scalarInputCount;
    const void* structureInput;
    uint32_t structureInputSize;
    void* structureInputDescriptor;
    uint64_t* scalarOutput;
    uint32_t scalarOutputCount;
    void* structureOutput;
    uint32_t structureOutputSize;
    void* structureOutputDescriptor;
    uint32_t structureOutputDescriptorSize;
    uint32_t __reservedA;
    void** structureVariableOutputData;
    uint32_t __reserved[30];
};
struct IOExternalMethodDispatch {
    IOReturn (*function)(OSObject* target, void* reference, IOExternalMethodArguments* arguments);
    uint32_t checkScalarInputCount;
    uint32_t checkStructureInputSize;
    uint32_t checkScalarOutputCount;
    uint32_t checkStructureOutputSize;
};

class IOUserClient : public IOService {
protected:
    task_t fTask = 0;
public:
    virtual bool initWithTask(task_t owningTask, void* /*securityID*/, UInt32 /*type*/, OSDictionary* /*properties*/) {
        fTask = owningTask; return true;
    }
    virtual bool start(IOService* provider) override { return IOService::start(provider); }
    virtual void stop(IOService* provider) override { IOService::stop(provider); }
    virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments* arguments,
                                    IOExternalMethodDispatch* dispatch, OSObject* target, void* reference) {
        (void)selector;
        if (!dispatch) return kIOReturnBadArgument;
        if (arguments->scalarInputCount != dispatch->checkScalarInputCount && dispatch->checkScalarInputCount != 0xFFFFFFFFu)
            return kIOReturnBadArgument;
        if (arguments->structureInputSize != dispatch->checkStructureInputSize && dispatch->checkStructureInputSize != 0xFFFFFFFFu)
            return kIOReturnBadArgument;
        if (arguments->scalarOutputCount < dispatch->checkScalarOutputCount && dispatch->checkScalarOutputCount != 0xFFFFFFFFu)
            return kIOReturnBadArgument;
        if (arguments->structureOutputSize < dispatch->checkStructureOutputSize && dispatch->checkStructureOutputSize != 0xFFFFFFFFu)
            return kIOReturnBadArgument;
        return dispatch->function(target, reference, arguments);
    }
    virtual IOReturn clientMemoryForType(UInt32 /*type*/, IOOptionBits* /*options*/, IOMemoryDescriptor** memory) {
        *memory = nullptr; return kIOReturnUnsupported;
    }
};
