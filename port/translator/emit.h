// The translator: a guest function as AArch64 code (third_party/3dsrecomp/tools/recomp/a64.py, which has the register map and the why),
// or as x86-64 code with TRANSLATOR_X64 (emit_x64.cpp)
#pragma once
#include <string>

#include "program.h"

namespace translator {

#ifdef TRANSLATOR_X64
enum Import : u32 { RT_DISPATCH, RT_SVC, RT_PREEMPT, RT_UNDEFINED, RT_JMP_TAIL, RT_STEP, IMPORTS };

// four bytes of the code that wait for where something ends up: its distance from their end
struct Ref {
    enum Kind : u8 {
        FUNC,     // the function with key `to`, as the code calls it
        ENTRY,    // the same function, as the runtime does
        RUNTIME,  // the word that holds the address of the runtime's function `to` (an Import)
        SLOT,     // the word that holds the address of `to`, G_MEM or PREEMPT_FLAG
        ENTER,    // emit_enter's code
    };
    u32 at;  // their first, in Code::text
    u32 to;
    Kind kind;
};
using Unit = u8;           // what Code::text and the places in it are counted in
constexpr u32 ENTRY_SIZE = 12;  // an entry comes right before its function
#else
enum Import : u32 { RT_DISPATCH, RT_SVC, RT_PREEMPT, RT_UNDEFINED, RT_JMP_TAIL, IMPORTS };

// a word of the code that waits for where something ends up
struct Ref {
    enum Kind : u8 {
        FUNC,      // b, bl: the function with key `to`
        RUNTIME,   // b, bl: the runtime's function `to` (an Import)
        GOT_PAGE,  // adrp: the page of the word that holds an address: `to` is G_MEM, PREEMPT_FLAG or a function's key
        GOT_LOW,   // ldr x: that word
    };
    u32 at;  // the word's number in Code::text
    u32 to;
    Kind kind;
};
using Unit = u32;
constexpr u32 ENTRY_SIZE = 0;
#endif
constexpr u32 G_MEM = ~0u, PREEMPT_FLAG = ~0u - 2;  // (no function has these keys)

struct Code {
    std::vector<Unit> text;
    std::vector<Ref> refs;
    std::vector<u32> start;        // by function (Program::keys): where it is
    struct Entry {
        u32 addr, function, number;
    };
    std::vector<Entry> resumes;    // safe code's return points: (address, function by number, what it is called with to go on there)
    std::vector<u32> interpreted;  // the functions (by number) left to the runtime's interpreter
};

// adds keys[k]'s code to the end. What it can't translate becomes a jump to the runtime, which interprets it.
void emit_function(Program &p, u32 k, Walk &w, Code &out);
#ifdef TRANSLATOR_X64
void emit_enter(Code &out);
#endif

}  // namespace translator
