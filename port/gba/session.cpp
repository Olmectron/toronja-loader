#include "session.h"

#include "../../third_party/3dsrecomp/runtime/localplay.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <time.h>
#include <utility>

namespace gbx {
namespace {
s64 clock_of(const Machine &m) { return m.a ? gba_clock(*m.a) : gb_clock(*m.b); }
void set_clock(Machine &m, s64 base) {
    if (m.a) m.a->s.clock_base = base, m.a->s.clock_from = gba_now(*m.a);
    else m.b->s.clock_base = base, m.b->s.clock_from = gb_now(*m.b);
}
// the versions of a game that are made to be linked begin their titles alike, and other games' seldom do: six letters of it. 0: none
u32 family_of(const Cartridge &c) {
    if (c.size < 0x150) return 0;
    const u8 *t = c.p + (c.advance ? 0xa0 : 0x134);
    u32 h = 2166136261u;
    for (int i = 0; i < 6; i++) h = (h ^ t[i]) * 16777619u;
    return *t ? h | 1 : 0;
}
constexpr double k_look = 1, k_look_wireless = 2.5;  // seconds of listening before a room of one's own (and up to half as much again; by the wireless, 2 more)
constexpr double k_linger = 10;          // the local wireless is let go so long after the game stopped asking: on again takes seconds
constexpr double k_lobby = 120;          // after so long others don't come by themselves any more: they may be in the middle of a match
constexpr u32 k_unused = 60 * 60;        // frames
const char *const k_elsewhere = "There they are linked already, with other versions of the game.";
const char *const k_let_go = "Nobody uses the cable any more: each goes on alone.";
}  // namespace

Session::Session(Game &g, FindCart f, std::string w) : game(g), find(std::move(f)), who(std::move(w)) {
    u64 x = (u64)std::chrono::steady_clock::now().time_since_epoch().count() ^ (u64)time(nullptr) << 32 ^ (u64)(uintptr_t)this;
    for (int i = 0; i < 3; i++) x = (x ^ x >> 31) * 0x9e3779b97f4a7c15ull;
    for (char c : who) x = (x ^ (u8)c) * 0x100000001b3ull;
    id = (u32)(x >> 32) | 1;
}
Session::~Session() { end(); }
void Session::end() { split(1), outside(), settle(), kept = nullptr; }

// ---------------------------------------------------------------- what takes time
void Session::send_out(bool slow, std::function<int()> f, std::function<void(int)> then) {
    settle();
    if (!slow) {
        const int n = f();
        if (then) then(n);
        return;
    }
    out_f = std::move(f), out_then = std::move(then);  // (it begins in `away`: who asked may still be in the middle of what came)
}
bool Session::away() {
    if (out_f) {
        out_back = false;
        out = std::thread([this, f = std::exchange(out_f, nullptr)] { out_n = f(), out_back = true; });
    }
    if (out.joinable() && !out_back) return true;
    settle();
    return false;
}
void Session::settle() {
    if (out_f) out_n = std::exchange(out_f, nullptr)();
    else if (out.joinable()) out.join();
    else return;
    if (const auto then = std::exchange(out_then, nullptr)) then(out_n);
}

// ---------------------------------------------------------------- the ones at this console
std::string Session::mate_save(int k) const {
    if (game.save_path.empty()) return "";
    return game.save_path.substr(0, game.save_path.rfind('.')) + ".p" + std::to_string(k + 1) + ".sav";
}
void Session::flush_mates(bool now) {
    for (int k = 1; k < 4; k++) {
        Machine &m = mates[k - 1];
        if (!m.a && !m.b) continue;
        bool &dirty = m.a ? m.a->save_dirty : m.b->save_dirty;
        u32 &quiet = m.a ? m.a->save_quiet : m.b->save_quiet;
        if (!dirty || mate_save(k).empty() || (!now && quiet < 40)) continue;
        dirty = false;
        const std::vector<u8> v = m.a ? gba_save_get(*m.a) : gb_save_get(*m.b);
        if (v.empty() || (m.b && !m.b->battery)) continue;
        if (!file_write(mate_save(k), {{v.data(), v.size()}})) dirty = true, quiet = 0;
    }
}
bool Session::split(int want) {
    want = std::clamp(want, 1, most());
    if (want == mine) return true;
    if (net.is_open()) outside();
    unlink();
    flush_mates(true);
    for (int k = want; k < 4; k++) mates[k - 1].stop();
    bool ok = true;
    for (int k = 1; k < want && ok; k++) {
        if (mates[k - 1].cart) continue;
        std::vector<u8> sv = file_read(mate_save(k));
        if (sv.empty()) sv = game.a ? gba_save_get(*game.a) : gb_save_get(*game.b);  // (the first time, a copy of the first one's)
        std::string err;
        ok = mates[k - 1].start(game.cart, sv, game.translated(), game.rom_path.empty() ? "" : game.dir + "/learned.bin", &err);
        if (!ok) say(err);
        else if (mates[k - 1].a) mates[k - 1].a->wall_clock = game.a->wall_clock;
        else mates[k - 1].b->wall_clock = game.b->wall_clock;
    }
    mine = ok ? want : 1;
    for (int k = mine; k < 4; k++) mates[k - 1].stop();
    outside();
    return ok;
}
// nobody at a distance: those here go on by themselves
void Session::outside() {
    settle();
    if (at != OUT) unlink();
    const bool later = slow();
    giving = self = quiet = loose = busy = false, net.patience = 5;
    all.clear(), names.clear(), at = OUT, hosting = room_open = joy = false, hub = -1, n = 1, me = 0;
    if (net.is_open()) send_out(later, [this] { return net.close(), 0; }, nullptr);
    if (mine < 2) return;
    Guest g;
    g.who = who, g.crc = game.cart->crc, g.size = game.cart->size, g.path = game.rom_path, g.seats = mine;
    all.push_back(g), hosting = true;
    sync();
}
void Session::over(const std::string &why) { outside(), say(why); }
void Session::leave() { outside(); }
int Session::total() const {
    int t = 0;
    for (const Guest &g : all) t += g.seats;
    return t;
}

bool Session::open(int how) {
    outside(), settle();
    if (net.open(how)) return say(how == Net::WIRELESS ? localplay::BY_WIRELESS : localplay::BY_NETWORK), true;
    say(how == Net::WIRELESS ? localplay::NO_WIRELESS : "There is no network.");
    return false;
}
Net::Room Session::room() const {
    Net::Room r;
    r.name = who, r.what = game.rom_path.empty() ? "No cartridge" : game.name;
    r.kind = game.advance ? ROOM_ADVANCE : ROOM_GAME_BOY, r.players = (u32)std::max(1, total()), r.most = (u32)most();
    r.extra = game.cart ? game.cart->crc : 0;
    r.by_itself = self, r.busy = busy, r.id = id, r.family = game.cart ? family_of(*game.cart) : 0;
    return r;
}
bool Session::host() {
    settle();
    if (!net.is_open()) return false;
    Guest g;
    g.who = who, g.crc = game.cart->crc, g.size = game.cart->size, g.path = game.rom_path, g.seats = mine;
    all.clear(), all.push_back(g);
    send_out(slow(), [this, r = room()] { return (int)net.host(r); }, [this](int ok) {
        if (!ok) return no_room();
        hosting = room_open = true, n = 1, me = 0, loose = self, waiting_from = net_seconds();
        if (net.way() == Net::WIRELESS && std::exchange(denied, false) && self) say(localplay::BY_WIRELESS), sorry = -1e9;  // (flight mode was turned off)
        sync();
    });
    return room_open || away();
}
void Session::no_room() {
    const bool own = self, wireless = net.way() == Net::WIRELESS;
    outside();
    if (!own) say("The room couldn't be made.");
    if (!own) return;
    next = net_seconds() + 20;
    if (wireless && net_seconds() - sorry > 300) say(localplay::NO_WIRELESS), sorry = net_seconds(), denied = true;
}
std::vector<Net::Room> Session::rooms() {
    settle();
    std::vector<Net::Room> v = net.rooms();
    const u32 kind = game.advance ? ROOM_ADVANCE : ROOM_GAME_BOY;
    v.erase(std::remove_if(v.begin(), v.end(), [&](const Net::Room &r) { return r.kind != kind && !(r.kind == ROOM_GAMECUBE && game.advance); }), v.end());
    return v;
}
bool Session::join(const Net::Room &r) {
    if (r.players + (u32)mine > r.most) return say(mine > 1 && r.players < r.most ? "There isn't room for all of you there." : "That room is full."), false;
    if (r.kind == ROOM_GAMECUBE && mine > 1) return say("A GameCube's port takes one player from each console."), false;
    settle();
    all.clear(), names.clear(), at = OUT, hosting = room_open = giving = loose = busy = false, hub = -1;  // (out of its own)
    going = r.id ? r.id : r.addr;
    send_out(slow(), [this, r] { return net.alone(), net.join(r); }, [this, r](int peer) { joined(r, peer); });
    return hub >= 0 || away();
}
void Session::joined(const Net::Room &r, int peer) {
    if (peer < 0) {
        if (self) refused[going] = net_seconds() + 5;
        else say("The room isn't there any more.");
        return;
    }
    hub = peer;
    unlink();
    joy = r.kind == ROOM_GAMECUBE, at = JOINING, hosting = giving = false, began = net_seconds();
    net.patience = joy ? 40 : r.by_itself ? 12 : 5;  // (the other may have to look for the file in many)
    loose = r.by_itself;
    Put p;
    p << (joy ? k_joy_version : k_link_version) << (u32)(game.advance ? ROOM_ADVANCE : ROOM_GAME_BOY) << (u8)mine;
    p.str(who) << game.cart->crc << game.cart->size;
    p.str(game.rom_path);
    net.send(hub, M_HELLO, p.v), net.poll();
}
void Session::unlink() {  // our machine goes on alone
    if (!cable.n && !joy && !was_exact) return;
    ahead = 2, calm = 20, eased = false;
    cable.clear();
    for (int i = 4; i--;) others[i].stop();
    for (Machine &m : mates) {
        if (m.a) m.a->s.clock_base = 0;
        if (m.b) m.b->s.clock_base = 0;
    }
    if (game.a) game.a->s.clock_base = 0, gba_exact(*game.a, was_exact);
    if (game.b) game.b->s.clock_base = 0;
    // (another thread may have run it, linked)
    if (game.a) rec_gba_here(*game.a);
    if (game.b) rec_gb_here(*game.b);
    frames.clear(), sums.clear(), chunks.clear();
    was_exact = false;
}
std::string Session::said() {
    std::string t;
    t.swap(text);
    return t;
}
std::string Session::about() const {
    if (at == OUT) return "";
    if (hosting && !room_open) return std::to_string(n) + " players here";
    if (self && at == WAITING) return "The game looks for others: waiting for them";
    if (at == WAITING || (hosting && all.size() < 2)) return "The room is open: waiting for others";
    if (giving) return "Sending the game: " + std::to_string(told) + "%";
    if (at == JOINING) return "Joining...";
    if (joy) return "On a GameCube's controller port";
    std::string t = std::to_string(n) + " players:";
    for (size_t i = 0; i < names.size(); i++) t += (i ? ", " : " ") + names[i];
    return t;
}

std::string Session::pace() const {
    if (at != PLAYING) return "";
    double most = hosting ? 0 : net.round_trip(hub);
    for (size_t i = 1; hosting && i < all.size(); i++) most = std::max(most, net.round_trip(all[i].peer));
    char t[80];
    snprintf(t, sizeof t, ", %.0f ms there and back, buttons %d ahead", most * 1000, ahead);
    return t;
}

// ---------------------------------------------------------------- by itself
void Wants::look(Machine &m, double t) {
    ran++;
    if (m.a) {
        const u32 use = std::exchange(m.a->port_use, 0);
        const bool multi = !(ld<u16>(m.a->s.io + 0x134) & 0x8000) && (ld<u16>(m.a->s.io + 0x128) >> 12 & 3) == 2;
        if (!multi) left = -1e9;
        const u32 says = multi ? ld<u16>(m.a->s.io + 0x12a) : ld<u32>(m.a->s.io + 0x120);
        const bool sends = (use & PORT_SEND) && (!tired || says != said);
        said = says;
        const bool waits = gba_waits(*m.a) || sends || t < left;  // (looking for the adapter some had, at the start, takes a dozen frames)
        held = std::clamp(held + (waits ? 3 : -1), 0, 180);
        joy = (ld<u16>(m.a->s.io + 0x134) & 0xc000) == 0xc000;
        if (held >= 90) asked = t;
    } else {
        const u32 use = std::exchange(m.b->port_use, 0);
        if ((use & PORT_SEND) && (++sends > 1 || ran > 300)) asked = t;  // (one at the very start is only making the port ready)
        if ((use & (PORT_LISTEN | PORT_SEND)) || (m.b->s.io[2] & 0x81) == 0x80) {  // (it may wait so for as long as it likes)
            if (t - heard > 5) spell = ran;
            heard = t;
        }
    }
}
// is that room one for this game now?
bool Session::fits(const Net::Room &r, int want) const {
    const auto no = refused.find(r.id ? r.id : r.addr);
    if (r.id == id || r.busy || (no != refused.end() && net_seconds() < no->second)) return false;
    if (r.kind == ROOM_GAMECUBE) return game.advance && (no_cartridge() || (want == Wants::ASK && wants.joy));
    if (r.kind != (u32)(game.advance ? ROOM_ADVANCE : ROOM_GAME_BOY) || r.players >= r.most) return false;
    if (no_cartridge()) return r.extra != game.cart->crc;  // (whoever has one)
    if (wants.joy && game.advance) return false;
    if (!r.by_itself && (want != Wants::ASK || r.extra != game.cart->crc)) return false;  // (made by hand: only for whom it's surely meant)
    if (r.extra != game.cart->crc && (!r.family || r.family != family_of(*game.cart))) return false;
    return !room_open || !r.by_itself || r.players > 1 || r.id < id;  // (two alone, each in its own: the one of the smaller number stays)
}
void Session::bar() {
    if (no_cartridge()) return void(refused[going] = net_seconds() + 600);  // (waiting is all it does: only that room)
    barred = shy = true, idle_from = net_seconds(), wants.left = -1e9;
}
void Session::unroom() {
    all.clear(), names.clear();
    at = OUT, hosting = room_open = joy = giving = loose = busy = false, n = 1, me = 0, hub = -1;
    send_out(slow(), [this] { return net.alone(), 0; }, nullptr);
}
void Session::tend(bool on, int way) {
    const double t = net_seconds();
    const bool wireless = way == Net::WIRELESS;
    if (linked()) {
        wants.forget(t + 120);
        if (!self || !hosting || !net.is_open() || t < next) return;
        next = t + 0.5;
        if (!busy && t - linked_at > k_lobby) busy = true, net.update(room());
        if (!game.advance || t - linked_at > 10) return;
        if (wireless && (t - linked_at < 2 || t - linked_at > 6)) return;  // (a look around by the same radio that carries the game: a couple of them)
        // four that begin at once may end as two pairs. While they have only just met, all go to the room of the smaller number
        for (const Net::Room &r : net.rooms()) {
            if (!r.by_itself || r.busy || r.id >= id || r.kind != ROOM_ADVANCE || r.extra != game.cart->crc || r.players < 2 || r.players + (u32)total() > r.most) continue;
            log("[link] by itself: all to %s's\n", r.name.c_str());
            Put p;
            p.str("");
            for (size_t i = 1; i < all.size(); i++) net.send(all[i].peer, M_NO, p.v);
            net.poll();
            return over("");
        }
        return;
    }
    wants.look(game, t);
    if (away()) return;
    if (net.is_open() && !self) return;  // (the player's own doing)
    if (!on || mine > 1 || (self && net.way() != way)) {
        if (self) outside();
        return;
    }
    if (at == JOINING) {  // (a room whose console is gone is still heard of for a while)
        const bool answered = net.answered(hub);
        if (t - began > (!answered ? 2 : joy ? 60 : 20) && !giving) refused[going] = t + (answered ? 60 : 5), unroom(), next = t + 0.5;
        return;
    }
    int want = no_cartridge() ? (int)Wants::LISTEN : wants.now(t, game.advance);
    if (want == Wants::ASK) idle_from = t, shy &= barred;
    else if (t - idle_from > 10) barred = false;
    if (shy && want == Wants::LISTEN) want = Wants::NO;
    if (wireless && !barred) {
        // (that a Game Boy's game listens from its beginning says nothing, and isn't worth the console's Wi-Fi)
        if (want == Wants::LISTEN && !no_cartridge()) want = t - idle_from < 60 ? (int)Wants::ASK : wants.of_late() ? want : (int)Wants::NO;
        if (!want && t - idle_from < k_linger) return;
    }
    if (want && !barred && (want == Wants::ASK || wants.of_late())) {
        if (t - started > 30 || way != started_by) say(wireless ? localplay::BY_WIRELESS : localplay::BY_NETWORK);
        if (way != started_by) denied = false, sorry = -1e9;  // (what the other way had to say is over)
        started = t, started_by = way;
    }
    if ((!want || barred) && self && wireless) return outside();
    if (!want || barred) {
        if (room_open) unroom();  // (the network stays open, silent: closing it takes longer than a picture's time)
        looked = -1;
        return;
    }
    if (t < next) return;
    next = t + 0.2;
    if (!net.is_open()) {
        self = true, looked = -1;
        send_out(wireless, [this, way] { return (int)net.open(way); }, [this](int ok) {
            if (!ok) no_room();
        });
        if (away() || !self) return;
    }
    if (looked < 0) looked = t;
    const std::vector<Net::Room> rooms = net.rooms();
    // (who only listens never makes a room, which is where the rest finds out that flight mode is on)
    if (const bool no = !strcmp(localplay::began_words(), localplay::NO_WIRELESS); wireless && no != denied)
        denied = no, sorry = no ? t : -1e9, say(no ? localplay::NO_WIRELESS : localplay::BY_WIRELESS);
    const Net::Room *best = nullptr;
    const u32 crc = game.cart->crc;
    const auto better = [&](const Net::Room &a, const Net::Room &b) {
        if ((a.extra == crc) != (b.extra == crc)) return a.extra == crc;
        return a.players != b.players ? a.players > b.players : a.id < b.id;
    };
    for (const Net::Room &r : rooms)
        if (fits(r, want) && (!best || better(r, *best))) best = &r;
    if (best) {
        log("[link] by itself: to %s's\n", best->name.c_str());
        if (!join(*best)) refused[best->id ? best->id : best->addr] = t + 5, text.clear();
        return;
    }
    if (want != Wants::ASK || wants.joy) {
        if (room_open) unroom();
    } else if (!room_open && t - looked > (wireless ? k_look_wireless + (id >> 24) / 128.0 : k_look + (id >> 24) / 512.0)) {
        log("[link] by itself: a room\n");
        host();
    } else if (room_open && t - waiting_from > (wireless ? 20 : 8) && t - told_at > 600) {
        say(wireless ? "Nobody yet. LDN: both must have opened this program over the same game." : "Link cable: waiting for others on this network."), told_at = t;
    }
}
// linked by itself, for as long as it is used: by two at least. (A frame's; every console sees the same.) A Game Boy's port says little while
// the players think, so those that have talked have ten minutes
void Session::use_of_cable() {
    int users = 0;
    for (int i = 0; i < n; i++) {
        Machine &m = machine(i);
        const u32 use = std::exchange(m.a ? m.a->port_use : m.b->port_use, 0);
        users += (use & PORT_PART) || (m.a && (gba_waits(*m.a) || m.a->s.boot));
    }
    unused = users > 1 ? 0 : unused + 1, exchanged |= users > 1;
}
u32 Session::unused_most() const { return game.advance ? k_unused : exchanged ? k_unused * 10 : k_unused * 2; }
// a file of another's game: one that is here already, or from the card (by itself, the game mustn't stop long for it)
std::shared_ptr<Cartridge> Session::cart_of(u32 crc, u32 size, const std::string &path) {
    if (crc == game.cart->crc && size == game.cart->size) return game.cart;
    if (size == 1024) return cartridge_none();
    for (const Machine &m : others)
        if (m.cart && m.cart->crc == crc && m.cart->size == size) return m.cart;
    if (kept && kept->crc == crc && kept->size == size) return kept;
    if (self && missing.count({crc, size})) return nullptr;
    const std::shared_ptr<Cartridge> c = find(crc, size, path, self ? 2 : loose ? 6 : 1e9);  // (the other one, by itself, waits no more than ten)
    if (c) kept = c;
    else missing.insert({crc, size});
    return c;
}

// ---------------------------------------------------------------- arriving, leaving, starting
void Session::sync() {  // (the host's) all stop, and give their machines
    epoch++;
    all.erase(std::remove_if(all.begin() + 1, all.end(), [](const Guest &g) { return g.gone; }), all.end());
    if (total() < 2) busy = false;
    net.update(room());
    if (total() < 2) {
        unlink();
        at = net.is_open() ? WAITING : OUT, n = 1, me = 0, names.clear();
        return;
    }
    at = SYNCING, began = net_seconds(), net.patience = self ? 10 : 40;
    Put p;
    p << epoch;
    for (size_t i = 1; i < all.size(); i++) all[i].have = all[i].ready = false, net.send(all[i].peer, M_SYNC, p.v);
    all[0].have = true, all[0].ready = false;
    if (all.size() == 1) start_if_all();
}
void Session::give(Put &p) {  // our machines, as they are
    if (game.a && !cable.n && !was_exact) was_exact = game.a->exact;  // (linked, all run the usual way)
    if (game.a) gba_exact(*game.a, false);
    for (int k = 0; k < mine; k++) {
        p << clock_of(seat(k));
        p.block(pack(seat(k).state()));
    }
}
void Session::give_state(u32 e) {
    Put p;
    p << e;
    give(p);
    net.send(hub, M_STATE, p.v);
}
void Session::start_if_all() {
    for (const Guest &g : all)
        if (!g.have) return;
    Put own;
    give(own);
    Take o(own.v);
    all[0].state.clear();
    for (int k = 0; k < mine; k++) {
        const s64 clock = o.get<s64>();
        all[0].state.push_back({clock, o.block()});
    }
    Put list;
    for (const Guest &g : all)
        for (size_t k = 0; k < g.state.size(); k++) {
            list.str(k ? g.who + " (" + std::to_string(k + 1) + ")" : g.who) << g.crc << g.size;
            list.str(g.path) << g.state[k].first;
            list.block(g.state[k].second);
        }
    int place = mine;
    for (size_t i = 1; i < all.size(); i++) {
        Put p;
        p << epoch << (u8)total() << (u8)place;
        p.v.insert(p.v.end(), list.v.begin(), list.v.end());
        net.send(all[i].peer, M_START, p.v), net.poll();
        place += all[i].seats;
    }
    Put p;
    p << (u8)total() << (u8)0;
    p.v.insert(p.v.end(), list.v.begin(), list.v.end());
    for (Guest &g : all) g.state.clear(), g.have = false, g.keys.clear();
    Take t(p.v);
    lacking = -1;
    if (!begin(t)) {
        int first = mine;  // (somebody's file isn't here: the rest go on)
        for (size_t i = 1; i < all.size() && lacking >= mine; first += all[i++].seats) {
            if (lacking >= first + all[i].seats) continue;
            Put p2;
            p2.str(who + " hasn't got your game's file.");
            net.send(all[i].peer, M_NO, p2.v), net.poll();
            all[i].gone = true;
            const std::string why = text;
            sync(), say(why);
            return;
        }
        return over(text);
    }
    all[0].ready = true;
    if (all.size() == 1) at = PLAYING;
}
// everybody's machines, as they are now: from a message
bool Session::begin(Take &t) {
    n = t.get<u8>(), me = t.get<u8>();
    if (n < 1 || n > most() || me + mine > n) return false;
    cable.clear();
    names.clear(), frames.clear(), sums.clear();
    std::shared_ptr<Cartridge> carts[4];
    for (int i = 0; i < n; i++)
        if (others[i].cart) carts[i] = others[i].cart;  // (one that was there already keeps its translation)
    bool ok = true;
    for (int i = 0; i < n && ok; i++) {
        names.push_back(t.str());
        const u32 crc = t.get<u32>(), size = t.get<u32>();
        const std::string path = t.str();
        const s64 clock = t.get<s64>();
        const std::vector<u8> packed = t.block();
        std::vector<u8> st;
        if (!t.ok || !unpack(packed.data(), packed.size(), st)) return say("The link broke down."), false;
        Machine &m = machine(i);
        if (ours(i)) {
            others[i].stop();
        } else if (!m.cart || m.cart->crc != crc || m.cart->size != size) {
            std::string err;
            const std::shared_ptr<Cartridge> c = cart_of(crc, size, path);
            if (!c) {
                const size_t s = path.find_last_of('/');
                lacking = i;
                say(names.back() + " plays another game, whose file isn't on this card: " + (s == std::string::npos ? path : path.substr(s + 1)));
                return false;
            }
            if (!m.start(c, {}, game.translated(), "", &err)) return say(err), false;
        }
        if (!m.set_state(st, true)) return say("The two consoles have different versions of the program."), false;
        // (a transfer under way ends as it would have: the game may be waiting for just that)
        if (m.a) gba_resched(*m.a), cable.add(m.a.get());
        else gb_resched(*m.b), cable.add(m.b.get());
        set_clock(m, clock);
        m.skip(!ours(i)), m.mute(i != me);
    }
    for (int i = n; i < 4; i++) others[i].stop();
    unused = 0, exchanged = false;
    ran = 0, sent = 0, late = 0, gap = false, late_since = changed = ran_at = net_seconds();
    at = SYNCING;
    return ok;
}

void Session::messages() {
    net.poll();
    Net::Msg m;
    while (net.next(m)) {
        Take t(m.d);
        if (hosting) {
            Guest *g = nullptr;
            for (Guest &x : all)
                if (x.peer == m.from && &x != &all[0]) g = &x;
            if (m.type == M_HELLO && !g) {
                Guest q;
                q.peer = m.from;
                const u32 version = t.get<u32>(), kind = t.get<u32>();
                q.seats = std::clamp<int>(t.get<u8>(), 1, 4), q.who = t.str(), q.crc = t.get<u32>(), q.size = t.get<u32>(), q.path = t.str();
                const Net::Room r = room();
                std::string no;
                if (!t.ok || version != k_link_version) no = "The two consoles have different versions of the program.";
                else if (kind != r.kind) no = "A Game Boy's game and an Advance's can't be linked.";
                else if (total() + q.seats > most()) no = "The room is full.";
                else if (self && total() > 1 && std::none_of(all.begin(), all.end(), [&](const Guest &x) { return x.crc == q.crc; })) no = k_elsewhere;  // (one of them may not have its file)
                else if (self && !cart_of(q.crc, q.size, q.path)) no = who + " has another version of the game, and not the file of yours.";
                if (!no.empty()) {
                    Put p;
                    p.str(no);
                    net.send(m.from, M_NO, p.v);
                    continue;
                }
                all.push_back(q), linked_at = net_seconds(), busy = false;
                say(q.who + " is here."), log("[link] %s arrived\n", q.who.c_str());
                sync();
                continue;
            }
            if (!g) continue;
            const u32 e = t.get<u32>();
            if (m.type == M_NO) {
                g->gone = true;
                Take u(m.d);
                say(g->who + ": " + u.str());
                sync();
                break;  // (the list changed)
            }
            if (e != epoch) continue;
            if (m.type == M_STATE) {
                g->state.clear();
                for (int k = 0; k < g->seats; k++) {
                    const s64 clock = t.get<s64>();
                    g->state.push_back({clock, t.block()});
                }
                g->have = t.ok;
                start_if_all();
                if (at == OUT) return;
            } else if (m.type == M_READY) {
                g->ready = true;
            } else if (m.type == M_KEYS) {
                std::vector<u16> k((size_t)g->seats);
                for (u16 &x : k) x = t.get<u16>();
                g->keys.push_back(k);
            } else if (m.type == M_SUM) {
                const u32 f = t.get<u32>();
                check(f, t.get<u64>());
            }
            if (at == SYNCING && m.type == M_READY && std::all_of(all.begin(), all.end(), [](const Guest &x) { return x.ready; })) {
                Put p;
                p << epoch;
                for (size_t i = 1; i < all.size(); i++) net.send(all[i].peer, M_GO, p.v);
                at = PLAYING, all[0].keys.clear(), net.patience = 5;
                log("[link] %d players, %.1f ms there and back\n", n, net.round_trip(all[1].peer) * 1000);
            }
            continue;
        }
        if (m.from != hub) continue;
        if (m.type == M_NO) {
            const std::string why = t.str();
            const bool passing = why.empty() || why == k_elsewhere || why == "The room is full." || why == "Every port has an Advance already." || why == "The game didn't arrive well.";
            refused[going] = net_seconds() + (passing ? 30 : 600);
            over(self && passing ? "" : why);
            return;
        }
        if (m.type == M_WANT) {
            giving = joy && at == JOINING, given = told = 0, began = net_seconds();
            continue;
        }
        if (m.type == M_CHUNK) {
            chunks.push_back(m.d);
            continue;
        }
        const u32 e = t.get<u32>();
        if (m.type == M_SYNC) {
            epoch = e, at = SYNCING, began = net_seconds(), net.patience = self ? 10 : 40, give_state(e);
        } else if (e != epoch && !(joy && m.type == M_START)) {
            continue;
        } else if (m.type == M_START) {
            epoch = e;
            bool ok;
            if (joy) {  // (the GameCube's side has it: from the state we gave, or the one it sends)
                const std::vector<u8> packed = t.block();
                std::vector<u8> st;
                ok = true;
                if (!packed.empty()) ok = unpack(packed.data(), packed.size(), st) && game.set_state(st);
                zero = t.get<u64>();
                set_clock(game, t.get<s64>());
                chunks.clear(), at = PLAYING, ran = 0, net.patience = 10;
                if (!text.size()) say("Connected to the GameCube.");
            } else {
                ok = begin(t);
            }
            if (!ok) {
                const std::string why = text;
                Put p;
                p.str(why.empty() ? "It couldn't go on." : why);
                net.send(hub, M_NO, p.v), net.poll(), net.poll();
                refused[going] = net_seconds() + 600;
                over(why);
                return;
            }
            Put p;
            p << epoch;
            net.send(hub, M_READY, p.v);
        } else if (m.type == M_GO) {
            at = PLAYING, net.patience = 5;
            if (self && names.size() && !quiet) say("Linked with " + names[0] + "."), quiet = true;
        } else if (m.type == M_FRAME) {
            std::vector<u16> k((size_t)n);
            for (u16 &x : k) x = t.get<u16>();
            if (t.ok) frames.push_back(k);
        }
    }
    if (giving) give_cart();
    // somebody gone?
    if (hosting) {
        bool any = false;
        for (size_t i = 1; i < all.size(); i++)
            if (!net.alive(all[i].peer)) all[i].gone = any = true, say(let_go() ? k_let_go : all[i].who + " left."), log("[link] %s left\n", all[i].who.c_str());
        if (any && let_go()) wants.rest();
        if (any) sync();
    } else if (at != OUT && !net.alive(hub)) {
        const bool was = linked();
        const bool own = self, idle = was && let_go();
        if (own && (!was || at == SYNCING)) refused[going] = net_seconds() + (was ? 60 : 5);
        if (idle) wants.rest();
        over(idle ? k_let_go : was ? "The link is over: the other console left." : own ? "" : "The room doesn't answer.");
    }
    net.poll();
}
void Session::poll() {
    if (away() || !net.is_open()) return;
    messages();
    if (at == JOINING && !giving && net_seconds() - began > 60) over(self ? "" : "The other console didn't answer.");
}

// ---------------------------------------------------------------- playing
void Session::check(u32 frame, u64 sum) {
    for (const auto &[f, s] : sums)
        if (f == frame && s != sum) {
            log("[link] the machines differ at frame %u: all start again from their own\n", frame);
            return sync();
        }
}
void Session::take_keys() {  // (the host's) the frames whose buttons are all here
    while (!all.empty() && std::all_of(all.begin(), all.end(), [](const Guest &g) { return !g.keys.empty(); })) {
        std::vector<u16> k;
        for (Guest &g : all) k.insert(k.end(), g.keys.front().begin(), g.keys.front().end()), g.keys.pop_front();
        Put p;
        p << epoch;
        for (u16 x : k) p << x;
        for (size_t i = 1; i < all.size(); i++) net.send(all[i].peer, M_FRAME, p.v);
        frames.push_back(k);
    }
}
void Session::run_frame(const std::vector<u16> &k, s16 *pcm, int most, int *samples) {
    static s16 none[4096];
    for (int i = 0; i < n; i++) machine(i).set_keys(k[(size_t)i]);
    cable.run(cable.at + cable.frame());
    for (int i = 0; i < n; i++) {
        Machine &m = machine(i);
        s16 *const to = i == me ? pcm + *samples * 2 : none;
        const int room = i == me ? most - *samples : 2048, got = m.a ? gba_audio(*m.a, to, room) : gb_audio(*m.b, to, room);
        if (i == me) *samples += got;
    }
    use_of_cable();
    if (++ran % 64) return;
    flush_mates(false);
    if (!net.is_open()) return;
    u64 sum = 0;
    for (int i = 0; i < n; i++) sum = (sum ^ machine(i).sum()) * 0x9e3779b97f4a7c15ull;
    if (hosting) {
        sums.push_back({ran, sum});
        if (sums.size() > 8) sums.pop_front();
    } else {
        Put p;
        p << epoch << ran << sum;
        net.send(hub, M_SUM, p.v);
    }
}
int Session::step(const u32 *keys, s16 *pcm, int most, int *samples, bool menu) {
    *samples = 0;
    messages();
    if ((at == SYNCING || at == JOINING) && net_seconds() - began > (self ? 15 : 40)) over("The other console didn't answer.");
    if (at != PLAYING) {
        if (net_seconds() - std::max(began, ran_at) > 2) log("[link] %.0f s getting ready; %s\n", net_seconds() - began, net.state().c_str()), ran_at = net_seconds();
        if (linked()) net.wait(4);
        return 0;
    }
    if (joy) {
        Put p;
        p << (u16)keys[0];
        net.send(hub, M_KEYS, p.v), net.poll();
        const double until = net_seconds() + 0.006;
        while (chunks.empty() && at == PLAYING && net_seconds() < until) net.wait(2), messages();
        int f = 0;
        const size_t have = chunks.size();
        while (!chunks.empty() && at == PLAYING && f < (have > 4 ? 3 : have > 2 ? 2 : 1)) f += run_chunk(pcm, most, samples);
        return f;
    }
    // our buttons, for a frame a little ahead (nobody presses them while the menu is open: as far as it goes, so that the others don't wait for its drawing)
    const u32 far = menu ? 8 : (u32)ahead;
    while (sent <= ran + (net.is_open() && (!hosting || all.size() > 1) ? far : 0)) {
        if (hosting) all[0].keys.emplace_back(keys, keys + mine);
        else {
            Put p;
            p << epoch;
            for (int i = 0; i < mine; i++) p << (u16)keys[i];
            net.send(hub, M_KEYS, p.v);
        }
        sent++;
    }
    if (hosting) take_keys();
    net.poll();
    const double from = net_seconds();
    while (frames.empty() && at == PLAYING && net_seconds() - from < 0.008) {
        net.wait(2), messages();
        if (at == PLAYING && hosting) take_keys(), net.poll();
    }
    if (at != PLAYING) return 0;
    if (frames.empty() && net_seconds() - ran_at > 1.5) log("[link] nothing for %.1f s: frame %u, %u sent; %s\n", net_seconds() - ran_at, ran, sent, net.state().c_str()), ran_at += 1;
    if (frames.empty()) {  // (late: if it goes on, the buttons go further ahead)
        if (std::exchange(gap, true) || menu) return 0;  // (one long wait is one: no number of frames would have covered it)
        if (net_seconds() - late_since > 5) late = 0, late_since = net_seconds();
        if (++late >= 5 && ahead < 8) ahead++, late = 0, changed = net_seconds(), calm = std::exchange(eased, false) ? std::min(calm * 2, 600.0) : calm, log("[link] the network is slow: the buttons go %d frames ahead\n", ahead);
        return 0;
    }
    gap = false;
    if (ahead > 2 && net_seconds() - changed > calm) ahead--, eased = true, changed = net_seconds();  // (it has gone well for long. If it was too soon, the next try waits longer)
    int f = 0;
    const size_t have = frames.size();
    while (!frames.empty() && f < (have > far + 1 ? 2 : 1)) {
        const std::vector<u16> k = frames.front();
        frames.pop_front();
        run_frame(k, pcm, most, samples), f++;
    }
    ran_at = net_seconds();
    if (self && loose && unused > unused_most()) over(k_let_go), wants.rest();
    return f;
}

// The cartridge's file, a little at a time: no more on its way than a couple of pictures' time takes, so that neither side's game stops for it
void Session::give_cart() {
    const Cartridge &c = *game.cart;
    if (at != JOINING) return void(giving = false);
    while (given < c.size && net.waiting(hub) < (128 << 10)) {
        const u32 k = std::min<u32>(8192, c.size - given);
        Put p;
        p << given;
        p.v.insert(p.v.end(), c.p + given, c.p + given + k);
        net.send(hub, M_CART, p.v), given += k;
    }
    const u32 there = given - (u32)std::min<size_t>(given, net.waiting(hub)), part = (u32)((u64)there * 100 / c.size);
    if (part / 10 != told / 10) say("Sending the game: " + std::to_string(part / 10 * 10) + "%");
    told = part;
    if (given == c.size && !net.waiting(hub)) giving = false, began = net_seconds();
}

// a stretch of time of an Advance on a GameCube's port, as it went there
int Session::run_chunk(s16 *pcm, int most, int *samples) {
    const std::vector<u8> d = std::move(chunks.front());
    chunks.pop_front();
    Take t(d);
    gba_keys(*game.a, t.get<u16>());
    const u64 end = t.get<u64>(), sum = t.get<u64>();
    while (t.ok && t.p < t.end) {
        const u64 when = t.get<u64>();
        const u8 size = t.get<u8>();
        u8 out[8] = {}, in[8];
        for (u8 i = 0; i < size && i < 8; i++) out[i] = t.get<u8>();
        gba_run_to(*game.a, zero + when);
        joy_command(*game.a, out, size, in);
    }
    gba_run_to(*game.a, zero + end);
    *samples += gba_audio(*game.a, pcm + *samples * 2, most - *samples);
    if (sum && sum != game.sum()) {
        log("[joy] this machine and the GameCube's differ: its own is asked for\n");
        Put p;
        p << epoch;
        net.send(hub, M_BAD, p.v);
    }
    return 1;
}

}  // namespace gbx
