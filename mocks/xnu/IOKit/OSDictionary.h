#pragma once
#include "../libkern/c++/OSObject.h"
#include "OSBoolean.h"
#include "OSNumber.h"
#include "OSData.h"
#include <map>
#include <string>
class OSDictionary : public OSObject {
    std::map<std::string, OSObject*> m;
public:
    ~OSDictionary() override { for(auto &kv: m) if(kv.second) kv.second->release(); }
    bool setObject(const char* k, OSObject* v) { if(!k||!v) return false; auto it=m.find(k); if(it!=m.end()){ if(it->second) it->second->release(); it->second=v; v->retain(); return true;} m[k]=v; v->retain(); return true; }
    OSObject* getObject(const char* k) const { auto it=m.find(k); return it==m.end()?nullptr:it->second; }
    void removeObject(const char* k){ auto it=m.find(k); if(it!=m.end()){ if(it->second) it->second->release(); m.erase(it);} }
    static OSDictionary* withCapacity(unsigned){ return new OSDictionary(); }
};
