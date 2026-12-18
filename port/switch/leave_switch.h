// Ending a game so that the Homebrew loader can start another program in this process (leave_switch.cpp).
#pragma once
#include <string>
namespace leave {
void stay();                     // this thread isn't ended by end_threads()
void at_end(void (*fn)());       // called on this thread when end_threads() ends it
bool end_threads(int wait_ms, std::string &why);  // every other thread made with threadCreate, for good. From the main thread
bool clean(std::string &why);    // the stacks given back, and the heap as the loader gave it
}
