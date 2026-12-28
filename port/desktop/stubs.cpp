// What the desktop build leaves out for now, with the answers of a console that hasn't it: sharing the screen, local play, the amiibo reader,
// USB drives (a PC's are folders like any other), the HOME menu's icons, the clocks, the file server, and what is only for macOS.
#include <switch.h>

#include <atomic>
#include <string>

#include "../switch/clocks_switch.h"
#include "../switch/home_switch.h"
#include "../switch/leave_switch.h"
#include "../switch/share_switch.h"
#include "../switch/usb_switch.h"
#include "localplay.h"
#include "platform.h"
#include "rt.h"

void cloud_deleted() {}
void cloud_restored() {}
void cloud_save_written() {}
std::atomic<u32> g_live_host;
std::atomic<int> g_winshot_request;
extern "C" void switch_reap_threads() {}
extern "C" char *fake_heap_start = nullptr, *fake_heap_end = nullptr;
extern "C" {  // (gpu/vertex.cpp: no geometry shaders made into code beforehand)
extern const unsigned gs_native_count = 0;
extern const unsigned long long gs_native_table[1] = {};
}
namespace onescreen {
u32 host_mask(const char *) { return 0; }
}
namespace stacks {
void save_written(const std::string &) {}
}
namespace xfer {
void start() {}
void stop() {}
}
namespace prof {
void start() {}
void stop() {}
void register_current(const char *) {}
void in_frames() {}
}

namespace leave {
void stay() {}
void at_end(void (*)()) {}
bool end_threads(int, std::string &why) { return why = "not on a PC", false; }
bool clean(std::string &) { return true; }
}

namespace usb {
void add_device() {}
bool open(std::string &why) { return why = "a drive's files are in its own folders here", false; }
bool is_open() { return false; }
void close() {}
std::string about() { return ""; }
bool changed() { return false; }
void in_game(bool) {}
bool waiting() { return false; }
void give_up() {}
}

namespace home_menu {
bool from_icon() { return false; }
bool installed(u64) { return false; }
std::string author(const direct::Bytes &) { return ""; }
bool install(const Shortcut &, const std::vector<unsigned> &, std::string &why) { return why = "a PC has no HOME menu", false; }
bool remove(u64, std::string &why) { return why = "a PC has no HOME menu", false; }
}

namespace clocks {
const std::vector<int> &steps(int) {
    static const std::vector<int> none;
    return none;
}
int official_max(int) { return 0; }
const char *name(int) { return ""; }
void set(const int[COUNT]) {}
void release() {}
void tick() {}
void boosting(bool) {}
void read(unsigned hz[3]) { hz[0] = hz[1] = hz[2] = 0; }
int state(int) { return 0; }
int running_mhz(int) { return 0; }
}

namespace share {
void start(int) {}
void use_cores(uint32_t) {}
void stop() {}
int state() { return 0; }
bool wants_frame(int *) { return false; }
void submit_frame(const uint8_t *, int, int, int) {}
bool remote_pad(Pad &) { return false; }
bool take_menu_request() { return false; }
int take_layout_request() { return -1; }
int take_fps_request() { return -1; }
void set_status(uint32_t, bool, int) {}
void set_amiibo_wanted(bool) {}
bool take_amiibo(RemoteAmiibo &) { return false; }
bool receiver_connected() { return false; }
int amiibo_write(bool, uint32_t, const uint8_t[7], const uint8_t *, uint32_t) { return -1; }
void audio(const int16_t *, size_t) {}
}
