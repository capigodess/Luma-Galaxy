#pragma once

#include "Game/Util/Array.hpp"
#include <revolution.h>

// NameObj must be complete before the pointer-to-member-function typedefs
// below: the MSVC ABI gives an incomplete class a larger representation
// (24 bytes) than a complete one (8 bytes), so mixing the two across
// translation units corrupts the argument.
#include "Game/NameObj/NameObj.hpp"

typedef void (NameObj::*NameObjMethod)(void);
typedef void (NameObj::*NameObjMethodConst)(void) const;

class NameObjHolder {
public:
    NameObjHolder(int num);

    void add(NameObj* pObj);
    void suspendAllObj();
    void resumeAllObj();
    void syncWithFlags();
    void callMethodAllObj(NameObjMethod pMethod);
    void clearArray();
    NameObj* find(const char* pName);

private:
    /* 0x00 */ MR::Vector< MR::AssignableArray< NameObj* > > mObjArray1;
    /* 0x0C */ MR::Vector< MR::FixedArray< NameObj*, 16 > > mObjArray2;
};
