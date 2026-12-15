// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
// This code is based on Lua 5.x implementation licensed under MIT License; see lua_LICENSE.txt for details
#pragma once

#include "lua.h"
#include "lcommon.h"

#include <Roblox/Offsets.hpp>
#include <Roblox/Encryptions.hpp>

/*
** Union of all collectible objects
*/
typedef union GCObject GCObject;

/*
** Common Header for all collectible objects (in macro form, to be included in other objects)
*/
// clang-format off
#define CommonHeader \
    uint8_t memcat; uint8_t tt; uint8_t marked // memcat = 0x0, tt = 0x1, marked = 0x2
// clang-format on

/*
** Common header in struct form
*/
typedef struct GCheader
{
    CommonHeader;
} GCheader;

/*
** Union of all Lua values
*/
typedef union
{
    GCObject* gc;
    void* p;
    double n;
    int b;
    int64_t l;
    float v[2]; // v[0], v[1] live here; v[2] lives in TValue::extra
} Value;

/*
** Tagged Values
*/

typedef struct lua_TValue
{
    Value value;
    int extra[LUA_EXTRA_SIZE];
    int tt;
} TValue;

// Macros to test type
#define ttisnil(o) (ttype(o) == LUA_TNIL)
#define ttisnumber(o) (ttype(o) == LUA_TNUMBER)
#define ttisinteger(o) (ttype(o) == LUA_TINTEGER)
#define ttisstring(o) (ttype(o) == LUA_TSTRING)
#define ttistable(o) (ttype(o) == LUA_TTABLE)
#define ttisfunction(o) (ttype(o) == LUA_TFUNCTION)
#define ttisboolean(o) (ttype(o) == LUA_TBOOLEAN)
#define ttisuserdata(o) (ttype(o) == LUA_TUSERDATA)
#define ttisthread(o) (ttype(o) == LUA_TTHREAD)
#define ttisbuffer(o) (ttype(o) == LUA_TBUFFER)
#define ttislightuserdata(o) (ttype(o) == LUA_TLIGHTUSERDATA)
#define ttisvector(o) (ttype(o) == LUA_TVECTOR)
#define ttisupval(o) (ttype(o) == LUA_TUPVAL)
#define ttisclass(o) (ttype(o) == LUA_TCLASS)
#define ttisobject(o) (ttype(o) == LUA_TOBJECT)

// Macros to access values
#define ttype(o) ((o)->tt)
#define gcvalue(o) check_exp(iscollectable(o), (o)->value.gc)
#define pvalue(o) check_exp(ttislightuserdata(o), (o)->value.p)
#define nvalue(o) check_exp(ttisnumber(o), (o)->value.n)
#define lvalue(o) check_exp(ttisinteger(o), (o)->value.l)
#define vvalue(o) check_exp(ttisvector(o), (o)->value.v)
#define tsvalue(o) check_exp(ttisstring(o), &(o)->value.gc->ts)
#define uvalue(o) check_exp(ttisuserdata(o), &(o)->value.gc->u)
#define clvalue(o) check_exp(ttisfunction(o), &(o)->value.gc->cl)
#define hvalue(o) check_exp(ttistable(o), &(o)->value.gc->h)
#define bvalue(o) check_exp(ttisboolean(o), (o)->value.b)
#define thvalue(o) check_exp(ttisthread(o), &(o)->value.gc->th)
#define bufvalue(o) check_exp(ttisbuffer(o), &(o)->value.gc->buf)
#define upvalue(o) check_exp(ttisupval(o), &(o)->value.gc->uv)
#define classvalue(o) check_exp(ttisclass(o), &(o)->value.gc->lclass)
#define objectvalue(o) check_exp(ttisobject(o), &(o)->value.gc->lobject)

#define l_isfalse(o) (ttisnil(o) || (ttisboolean(o) && bvalue(o) == 0))

#define lightuserdatatag(o) check_exp(ttislightuserdata(o), (o)->extra[0])

// Internal tags used by the VM
#define LU_TAG_ITERATOR LUA_UTAG_LIMIT

/*
** for internal debug only
*/
#define checkconsistency(obj) LUAU_ASSERT(!iscollectable(obj) || (ttype(obj) == (obj)->value.gc->gch.tt))

#define checkliveness(g, obj) LUAU_ASSERT(!iscollectable(obj) || ((ttype(obj) == (obj)->value.gc->gch.tt) && !isdead(g, (obj)->value.gc)))

// Macros to set values
#define setnilvalue(obj) ((obj)->tt = LUA_TNIL)

#define setnvalue(obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.n = (x); \
        i_o->tt = LUA_TNUMBER; \
    }

#define setlvalue(obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.l = (x); \
        i_o->tt = LUA_TINTEGER; \
    }

#if LUA_VECTOR_SIZE == 4
#define setvvalue(obj, x, y, z, w) \
    { \
        TValue* i_o = (obj); \
        float* i_v = i_o->value.v; \
        i_v[0] = (x); \
        i_v[1] = (y); \
        i_v[2] = (z); \
        i_v[3] = (w); \
        i_o->tt = LUA_TVECTOR; \
    }
#else
#define setvvalue(obj, x, y, z, w) \
    { \
        TValue* i_o = (obj); \
        float* i_v = i_o->value.v; \
        i_v[0] = (x); \
        i_v[1] = (y); \
        i_v[2] = (z); \
        i_o->tt = LUA_TVECTOR; \
    }
#endif

#define setpvalue(obj, x, tag) \
    { \
        TValue* i_o = (obj); \
        i_o->value.p = (x); \
        i_o->extra[0] = (tag); \
        i_o->tt = LUA_TLIGHTUSERDATA; \
    }

#define setbvalue(obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.b = (x); \
        i_o->tt = LUA_TBOOLEAN; \
    }

#define setsvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TSTRING; \
        checkliveness(L->global, i_o); \
    }

#define setuvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TUSERDATA; \
        checkliveness(L->global, i_o); \
    }

#define setthvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TTHREAD; \
        checkliveness(L->global, i_o); \
    }

#define setbufvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TBUFFER; \
        checkliveness(L->global, i_o); \
    }

#define setclvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TFUNCTION; \
        checkliveness(L->global, i_o); \
    }

#define sethvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TTABLE; \
        checkliveness(L->global, i_o); \
    }

#define setptvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TPROTO; \
        checkliveness(L->global, i_o); \
    }

#define setupvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TUPVAL; \
        checkliveness(L->global, i_o); \
    }

#define setobj(L, obj1, obj2) \
    { \
        const TValue* o2 = (obj2); \
        TValue* o1 = (obj1); \
        *o1 = *o2; \
        checkliveness(L->global, o1); \
    }

#define setclassvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TCLASS; \
        checkliveness(L->global, i_o); \
    }


#define setobjectvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TOBJECT; \
        checkliveness(L->global, i_o); \
    }

/*
** different types of sets, according to destination
*/

// to stack
#define setobj2s setobj
// from table to same table (no barrier)
#define setobjt2t setobj
// to table (needs barrier)
#define setobj2t setobj
// to new object (no barrier)
#define setobj2n setobj
// to class instance or static member (needs barrier)
#define setobj2class setobj

#define setttype(obj, tt) (ttype(obj) = (tt))

#define iscollectable(o) (ttype(o) >= LUA_TSTRING)

typedef TValue* StkId; // index to stack elements

/*
** String headers for string table
*/
typedef struct TString
{
    CommonHeader;
    int16_t flag; // 0x4
    int16_t atom; // 0x6
    TString* next; // 0x8
    TSTRING_HASH_ENC<unsigned int> hash; // 0x10
    unsigned int len; // 0x14
    char data[1]; // 0x18
} TString;


#define getstr(ts) (ts)->data
#define svalue(o) getstr(tsvalue(o))

typedef struct Udata
{
    CommonHeader;

    uint8_t tag;

    int len;

    UDATA_META_ENC<struct LuaTable*> metatable;

    // userdata is allocated right after the header
    // while the alignment is only 8 here, for sizes starting at 16 bytes, 16 byte alignment is provided
    alignas(8) char data[1];
} Udata;

typedef struct LuauBuffer
{
    CommonHeader;

    unsigned int len;

    alignas(8) char data[1];
} Buffer;

enum FeedbackVectorSlotKind
{
    CALL_TARGET
};

struct FeedbackVectorSlot
{
    FeedbackVectorSlotKind kind;

    union
    {
        struct
        {
            uint32_t pc;
            uint32_t proto;
            uint32_t hits;
        } call_target;
    };
};

/*
** Function Prototypes
*/
// clang-format off
typedef struct Proto
{
    // 0.750 layout (census PID 13548): source@+0x08 VMValue2 -> TString,
    // lineinfo@+0x10 VMValue1 (line-delta bytes), debuginsn@+0x30
    // VMValue4 (null = -addr), debugname@+0x48 VMValue4 -> TString,
    // k@+0x60 plain TValue array (verified double+tt slots), code@+0x68
    // plain (permuted bytecode), abslineinfo@+0x70 VMValue1 (increasing
    // line ints), codeentry@+0x80 == code, optimized@+0x88 plain Proto*.
    // Int block: sizelineinfo@+0x98, bytecodeid@+0x9C, linegaplog2@+0xA0,
    // sizep@+0xA4, sizek@+0xA8, sizecode@+0xAC, linedefined@+0xB0,
    // sizelocvars@+0xB4, sizeupvalues@+0xB8, sizetypeinfo@+0xBC.
    CommonHeader;
    uint8_t flags; // 0x03
    uint8_t is_vararg; // 0x04
    uint8_t numparams; // 0x05
    uint8_t nups; // 0x06
    uint8_t maxstacksize; // 0x07
    PROTO_SOURCE_ENC<TString*> source; // 0x08
    PROTO_LINEINFO_ENC<uint8_t*> lineinfo; // 0x10
    PROTO_USERDATA_ENC<void*> userdata; // 0x18
    void* execdata; // 0x20
    VMValue3<uintptr_t> exectarget; // 0x28
    PROTO_DEBUGINSN_ENC<uint8_t*> debuginsn; // 0x30
    struct Proto** p; // 0x38
    PROTO_LOCVARS_ENC<struct LocVar*> locvars; // 0x40
    PROTO_DEBUGNAME_ENC<TString*> debugname; // 0x48
    GCObject* gclist; // 0x50
    TString** upvalues; // 0x58
    TValue* k; // 0x60
    Instruction* code; // 0x68
    PROTO_ABSLINEINFO_ENC<int*> abslineinfo; // 0x70
    PROTO_TYPEINFO_ENC<uint8_t*> typeinfo; // 0x78
    Instruction* codeentry; // 0x80
    struct Proto* optimized; // 0x88
    struct Proto* deoptimized; // 0x90
    int sizelineinfo; // 0x98
    int bytecodeid; // 0x9C
    int linegaplog2; // 0xA0
    int sizep; // 0xA4
    int sizek; // 0xA8
    int sizecode; // 0xAC
    int linedefined; // 0xB0
    int sizelocvars; // 0xB4
    int sizeupvalues; // 0xB8
    int sizetypeinfo; // 0xBC
    FeedbackVectorSlot* feedbackvec; // 0xC0
    uint32_t feedbackvecsize; // 0xC8
    uint32_t funid; // 0xCC
    int execcount; // 0xD0 (pad to 0xD8 for cost alignment)
    uint64_t cost; // 0xD8
    void* lazychunk; // 0xE0 opaque LuauLazyChunk*
    uint64_t _pad_proto; // 0xE8
} Proto;
// clang-format on

typedef struct LocVar
{
    TString* varname;
    int startpc; // first point where variable is active
    int endpc;   // first point where variable is dead
    uint8_t reg; // register slot, relative to base, where variable is stored
} LocVar;

/*
** Upvalues
*/

typedef struct UpVal
{
    CommonHeader;
    uint8_t markedopen; // set if reachable from an alive thread (only valid during atomic)

    // 4 byte padding (x64)

    TValue* v; // points to stack or to its own value
    union
    {
        TValue value; // the value (when closed)
        struct
        {
            // global double linked list (when open)
            struct UpVal* prev;
            struct UpVal* next;

            // thread linked list (when open)
            struct UpVal* threadnext;
        } open;
    } u;
} UpVal;

#define upisopen(up) ((up)->v != &(up)->u.value)

/*
** Closures
*/

typedef struct Closure
{
    CommonHeader;
    uint8_t isC; // 0x03
    // S8.42: client order is stacksize@+0x04, preload@+0x05 (live
    // cldump PID 8540: task.wait closure bytes 20,0 vs ours 0,20).
    // Vendored consumers use field names, so swapping declarations
    // fixes the wire layout with no semantic change internally.
    uint8_t stacksize; // 0x04
    uint8_t preload; // 0x05
    uint8_t nupvalues; // 0x06
    GCObject* gclist; // 0x08
    struct LuaTable* env; // 0x10
    union
    {
        // 0.750 C-closure layout (live dump, task.spawn closure
        // 0x20424f2b650): +0x18 heap TString* (debugname), +0x20
        // VMValue3-encoded NULL (cont; stored == &field), +0x28 plain
        // image function pointer (f). The vendored order (f, cont,
        // debugname) read the debugname TString* as the function
        // pointer and jumped into the heap (PIDs 21200/8208).
        struct
        {
            TString* debugname; // 0x18 plain TString*
            CLOSURE_CONT_ENC<lua_Continuation> cont; // 0x20
            lua_CFunction f; // 0x28 plain
            TValue upvals[1]; // 0x30
        } c;
        struct
        {
            struct Proto* p; // 0x18
            TValue uprefs[1]; // 0x20
        } l;
    };
} Closure;

#define iscfunction(o) (ttype(o) == LUA_TFUNCTION && clvalue(o)->isC)
#define isLfunction(o) (ttype(o) == LUA_TFUNCTION && !clvalue(o)->isC)

/*
** Tables
*/

typedef struct TKey
{
    ::Value value;
    int extra[LUA_EXTRA_SIZE];
    unsigned tt : 4;
    int next : 28; // for chaining
} TKey;

typedef struct LuaNode
{
    TValue val;
    TKey key;
} LuaNode;

// copy a value into a key
#define setnodekey(L, node, obj) \
    { \
        LuaNode* n_ = (node); \
        const TValue* i_o = (obj); \
        n_->key.value = i_o->value; \
        memcpy(n_->key.extra, i_o->extra, sizeof(n_->key.extra)); \
        n_->key.tt = i_o->tt; \
        checkliveness(L->global, i_o); \
    }

// copy a value from a key
#define getnodekey(L, obj, node) \
    { \
        TValue* i_o = (obj); \
        const LuaNode* n_ = (node); \
        i_o->value = n_->key.value; \
        memcpy(i_o->extra, n_->key.extra, sizeof(i_o->extra)); \
        i_o->tt = n_->key.tt; \
        checkliveness(L->global, i_o); \
    }

// clang-format off
typedef struct LuaTable
{
    // 0.750 layout (census PID 11744/23260): nodemask8@+0x03 (63/127/7
    // = capacity-1), lsizenode@+0x04 (6 -> 64 registry nodes), safeenv
    // @+0x05, readonly@+0x06 (metatables nonzero, registry zero),
    // tmcache@+0x07 (metatables nonzero, registry zero). Array@+0x18
    // (registry: 16/16 sane TValue slots + thread ref at slot 5),
    // node@+0x10, metatable@+0x20, gclist@+0x28. Size 0x30.
    CommonHeader;
    uint8_t nodemask8; // 0x03
    uint8_t lsizenode; // 0x04
    uint8_t safeenv; // 0x05
    uint8_t readonly; // 0x06
    uint8_t tmcache; // 0x07
    int sizearray; // 0x08
    union
    {
        int lastfree; // 0x0C
        int aboundary; // 0x0C
    };
    LuaNode* node; // 0x10
    TValue* array; // 0x18
    GCObject* gclist; // 0x20 (gt's gclist == mainthread object; census PID 24096)
    struct LuaTable* metatable; // 0x28
} LuaTable;
static_assert(offsetof(Proto, userdata) == 0x18, "Proto::userdata offset (0.750)");
static_assert(offsetof(Proto, p) == 0x38, "Proto::p offset (0.750)");
static_assert(offsetof(Proto, code) == 0x68, "Proto::code offset (0.750)");
static_assert(offsetof(Proto, k) == 0x60, "Proto::k offset (0.750)");
static_assert(sizeof(Proto) == 0xF0, "Proto size (0.750)");
static_assert(offsetof(Closure, env) == 0x10, "Closure::env offset (0.749)");
static_assert(offsetof(Closure, c) == 0x18, "Closure::c offset (0.750)");
static_assert(offsetof(LuaTable, lsizenode) == 0x04, "LuaTable::lsizenode offset (0.750)");
static_assert(offsetof(LuaTable, node) == 0x10, "LuaTable::node offset (0.750)");
static_assert(offsetof(LuaTable, array) == 0x18, "LuaTable::array offset (0.750)");
static_assert(sizeof(LuaTable) == 0x30, "LuaTable size (0.750)");
// clang-format on

typedef struct LuauClass
{
    CommonHeader;

    GCObject* gclist;

    TString* name;

    // Mapping from offset to static members (only methods for now).
    TValue* staticmembers;

    // Mapping from member name to offset.
    LuaTable* memberstooffset;

    // Mapping from offset to member name.
    TString** offsettomember;

    // Metatable for this *class object*. At time of writing this only contains
    // __call, but we may add more metamethods to class objects in the future.
    LuaTable* metatable;

    // Metatable for instances of this class. NULL until the first metamethod
    // is added via luaR_addclassmember.
    LuaTable* instancemetatable;

    // Number of instance members that we expect instances of this class object
    // to have.
    int numberofinstancemembers;

    // Total number of members that we expect this class object to have between
    // instance and static members.
    //
    // We store this number as an optimization. It's pretty rare that we need
    // to reference the specific number of static members, but it's very common
    // to reference the total number of members (for validating hot paths in
    // the interpreter) and the number of instance members (branching on
    // instance or static members, creating class instances).
    int numberofallmembers;

} LuauClass;

typedef struct LuauObject
{
    CommonHeader;

    GCObject* gclist;

    // The class object that this value is an instance of.
    LuauClass* lclass;

    // The number of members that this instance contains. We need this in order
    // to free ourselves if we got swept in the same GC cycle as our class
    // pointer.
    int numberofmembers;

    // The fields of this instance.
    TValue* members;

} LuauObject;

/*
** `module' operation for hashing (size is always a power of 2)
*/
#define lmod(s, size) (check_exp((size & (size - 1)) == 0, (cast_to(int, (s) & ((size)-1)))))

#define twoto(x) ((int)(1 << (x)))
#define sizenode(t) (twoto((t)->lsizenode))

#define luaO_nilobject reinterpret_cast<TValue*>(Offsets::Luau::LuaO_NilObject)

LUAI_DATA const TValue luaO_nilobject_;

#define ceillog2(x) (luaO_log2((x)-1) + 1)

LUAI_FUNC int luaO_log2(unsigned int x);
LUAI_FUNC int luaO_rawequalObj(const TValue* t1, const TValue* t2);
LUAI_FUNC int luaO_rawequalKey(const TKey* t1, const TValue* t2);
LUAI_FUNC int luaO_str2d(const char* s, double* result);
LUAI_FUNC int luaO_str2l(const char* s, int64_t* result, int base = 10);
LUAI_FUNC const char* luaO_pushvfstring(lua_State* L, const char* fmt, va_list argp);
LUAI_FUNC const char* luaO_pushfstring(lua_State* L, const char* fmt, ...);
LUAI_FUNC const char* luaO_chunkid(char* buf, size_t buflen, const char* source, size_t srclen);
