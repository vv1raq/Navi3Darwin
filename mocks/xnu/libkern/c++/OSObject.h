#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include "../OSTypes.h"

class OSObject;
class OSMetaClassBase { public: virtual ~OSMetaClassBase() = default; };
class OSMetaClass : public OSMetaClassBase {
public:
    const char* name;
    OSMetaClass* super;
    explicit OSMetaClass(const char* n, OSMetaClass* s=nullptr): name(n), super(s) {}
    virtual OSObject* alloc() const { return nullptr; }
};
class OSObject {
public:
    int retainCount = 1;
    virtual ~OSObject() = default;
    virtual void retain() { retainCount++; }
    virtual void release() { if(--retainCount <= 0) delete this; }
    virtual void free() { delete this; }
    virtual bool init() { return true; }
    virtual const OSMetaClass* getMetaClass() const { return nullptr; }
};
#define OSDeclareDefaultStructors(CLASS) \
public: static const OSMetaClass* metaClass; \
    virtual const OSMetaClass* getMetaClass() const override; \
    CLASS(); virtual ~CLASS() override;
#define OSDefineMetaClassAndStructors(CLASS, SUPER) \
    CLASS::CLASS() = default; CLASS::~CLASS() = default; \
    static OSMetaClass* CLASS##MetaClass() { static OSMetaClass m(#CLASS, nullptr); return &m; } \
    const OSMetaClass* CLASS::metaClass = CLASS##MetaClass(); \
    const OSMetaClass* CLASS::getMetaClass() const { return CLASS::metaClass; }
#define OSTypeID(o) ((o)?(o)->getMetaClass():nullptr)
template<typename T> static inline void OSSafeReleaseNULL(T*& obj){ if(obj){ obj->release(); obj = nullptr; } }
#define OSDynamicCast(type, inst) (dynamic_cast<type*>(inst))
