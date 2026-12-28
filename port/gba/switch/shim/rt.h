// What port/switch/localplay_switch.cpp takes from the 3DS runtime's rt.h: its log, and the way to the card
#pragma once
#include "../../../card.h"
namespace gbx {
void log(const char *fmt, ...);
}
#define LOG(...) gbx::log(__VA_ARGS__)
