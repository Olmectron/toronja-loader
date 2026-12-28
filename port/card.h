// The start of every path to the player's files: the console's SD card, or on a PC the folder the program works in (its own).
#pragma once
#ifndef CARD
#ifdef TORONJA_DESKTOP
#define CARD "."
#else
#define CARD "sdmc:"
#endif
#endif

// The same, for what differs in the menus: no television or battery, clocks, HOME menu or other renderer to choose there
#ifdef TORONJA_DESKTOP
constexpr bool k_desktop = true;
#define THE_CARD "this PC"  // (where the player's files are, in what the menus say)
#define ITS_DISK "disk"
#define MENU_KEYS "(Escape)"
#define NEXT_LAYOUT_KEY "Tab, or a controller's right stick (R3),"
#else
constexpr bool k_desktop = false;
#define THE_CARD "the card"
#define ITS_DISK "card"
#define MENU_KEYS "(+ and -)"
#define NEXT_LAYOUT_KEY "the right stick (R3)"
#endif
