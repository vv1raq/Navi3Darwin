// Mock IOKit/IOTimerEventSource.h for host tests
#ifndef MOCK_IOTIMEREVENTSOURCE_H
#define MOCK_IOTIMEREVENTSOURCE_H

#include <IOKit/IOTypes.h>
#include <IOKit/IOInterruptEventSource.h>

class IOTimerEventSource : public IOEventSource {
public:
    static IOTimerEventSource *timerEventSource(OSObject *owner, IOEventSource::Action action) { (void)owner; (void)action; return nullptr; }
    virtual bool init(OSObject *owner, IOEventSource::Action action) { (void)owner; (void)action; return false; }
    virtual void free(void) {}
    virtual void setTimeout(uint64_t microseconds) { (void)microseconds; }
    virtual uint64_t getTimeout(void) const { return 0; }
    virtual bool isEnabled(void) const { return false; }
    virtual bool enable(void) { return false; }
    virtual bool disable(void) { return false; }
};

#endif
