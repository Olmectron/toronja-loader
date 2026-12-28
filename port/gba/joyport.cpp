// Advances on a GameCube's controller ports, on the GameCube's side (joyport.h)
#include "joyport.h"
#include "session.h"

#include <algorithm>

namespace gbx {

struct JoyPorts::In {
    struct Port {
        int peer = -1;
        std::string who;
        Machine m;
        u64 zero = 0;
        u16 keys = 0, used = 0;
        u32 epoch = 0, chunks = 0;
        bool on = false;
        std::vector<u8> log;  // this field's commands
        std::shared_ptr<Cartridge> coming, last;  // the player's file, on its way; the last that came: kept in memory, for another time
        std::string path;
        u32 got = 0, crc = 0, wanted = 0;
    };
    Net net;
    Port port[4];
    u32 ports = 0;
    u64 t = 0;
    std::string room, base, text;

    Net::Room about() const {
        Net::Room r;
        r.name = room, r.what = "GameCube", r.kind = ROOM_GAMECUBE;
        r.most = (u32)__builtin_popcount(ports) + 1, r.players = 1;
        for (const Port &p : port) r.players += p.peer >= 0;
        return r;
    }
    void no(int peer, const std::string &why) {
        Put p;
        p.str(why);
        net.send(peer, M_NO, p.v), text = why;
    }
    void free_port(Port &p) {
        p.peer = -1, p.on = false, p.m.stop(), p.log.clear(), p.coming.reset();
        net.update(about());
    }
    void start(Port &p, bool with_state) {
        Put s;
        s << p.epoch;
        s.block(with_state ? pack(p.m.state()) : std::vector<u8>());
        p.zero = gba_now(*p.m.a) - t;
        const s64 clock = gba_clock(*p.m.a);
        p.m.a->s.clock_base = clock, p.m.a->s.clock_from = gba_now(*p.m.a);
        s << p.zero << clock;
        net.send(p.peer, M_START, s.v);
        p.on = true, p.log.clear(), p.used = p.keys;
        gba_keys(*p.m.a, p.used);
    }
    std::shared_ptr<Cartridge> known(u32 crc, u32 size) const {
        for (const Port &p : port)
            for (const auto &c : {p.m.cart, p.last})
                if (c && c->crc == crc && c->size == size) return c;
        return nullptr;
    }
    bool insert(Port &p, std::shared_ptr<Cartridge> c) {
        std::string err;
        if (!p.m.start(c, {}, true, "", &err)) return no(p.peer, err), free_port(p), false;
        p.m.skip(true), p.m.mute(true);
        Put q;
        q << ++p.epoch;
        net.send(p.peer, M_SYNC, q.v);
        return true;
    }
    void piece(Port &p, Take &d);
    void messages();
};
// Some of the player's file. Nothing of it goes to the card
void JoyPorts::In::piece(Port &p, Take &d) {
    const u32 at = d.get<u32>();
    const size_t n = (size_t)(d.end - d.p);
    if (!p.coming || !d.ok) return;
    if (at != p.got || !n || n > p.coming->size - p.got) return no(p.peer, "The game didn't arrive well."), free_port(p);
    memcpy(p.coming->p + at, d.p, n);
    p.crc = crc_more(p.crc, d.p, n);
    const u32 tenth = (u32)((u64)p.got * 10 / p.coming->size);
    p.got += (u32)n;
    if (const u32 now = (u32)((u64)p.got * 10 / p.coming->size); now != tenth) text = "Port " + std::to_string(&p - port + 1) + ": its game is coming, " + std::to_string(now * 10) + "%";
    if (p.got < p.coming->size) return;
    std::shared_ptr<Cartridge> c = std::move(p.coming);
    p.coming.reset();
    if (!cartridge_filled(*c, p.crc, p.wanted, p.path) || !c->advance) return no(p.peer, "The game didn't arrive well."), free_port(p);
    p.last = c;
    insert(p, c);
}

JoyPorts::JoyPorts() : in(std::make_unique<In>()) {}
JoyPorts::~JoyPorts() { close(); }
bool JoyPorts::open(const char *room, int how, u32 ports, const char *base) {
    close();
    in->room = room, in->ports = ports & 15, in->base = base, in->t = 0;
    if (!in->net.open(how)) return false;
    if (in->net.host(in->about())) return true;
    return in->net.close(), false;
}
void JoyPorts::close() {
    in->net.close();
    for (In::Port &p : in->port) p.m.stop(), p = In::Port();
}
bool JoyPorts::is_open() const { return in->net.is_open(); }
bool JoyPorts::there(int n) const { return n >= 0 && n < 4 && in->port[n].on; }
std::string JoyPorts::player(int n) const { return there(n) ? in->port[n].who : ""; }
std::string JoyPorts::said() {
    std::string s;
    s.swap(in->text);
    return s;
}

void JoyPorts::In::messages() {
    net.poll();
    Net::Msg m;
    while (net.next(m)) {
        Take d(m.d);
        Port *p = nullptr;
        for (Port &x : port)
            if (x.peer == m.from) p = &x;
        if (m.type == M_HELLO && !p) {
            const u32 version = d.get<u32>(), kind = d.get<u32>();
            d.get<u8>();
            const std::string name = d.str();
            const u32 crc = d.get<u32>(), size = d.get<u32>();
            const std::string path = d.str();
            if (!d.ok || version != k_joy_version || kind != ROOM_ADVANCE) {
                no(m.from, "The two consoles have different versions of the program.");
                continue;
            }
            for (int i = 0; i < 4 && !p; i++)
                if ((ports >> i & 1) && port[i].peer < 0) p = &port[i];
            if (!p) {
                no(m.from, "Every port has an Advance already.");
                continue;
            }
            std::shared_ptr<Cartridge> c = size == 1024 ? cartridge_none() : known(crc, size);
            if (!c) c = cartridge_find(base, crc, size, path);
            if (!c && (size < 0x150 || size > (32u << 20))) {
                no(m.from, "This isn't a game's image.");
                continue;
            }
            p->peer = m.from, p->who = name, p->on = false, p->keys = p->used = 0;
            net.update(about());
            if (c) {
                insert(*p, c);
                continue;
            }
            p->last.reset();
            p->coming = cartridge_room(size), p->path = path, p->got = p->crc = 0, p->wanted = crc;
            if (!p->coming) no(m.from, "There isn't enough memory."), free_port(*p);
            else net.send(m.from, M_WANT, std::vector<u8>());
            continue;
        }
        if (!p) continue;
        if (m.type == M_KEYS) {
            p->keys = d.get<u16>();
            continue;
        }
        if (m.type == M_NO) {
            text = p->who + ": " + d.str(), free_port(*p);
            continue;
        }
        if (m.type == M_CART) {
            piece(*p, d);
            continue;
        }
        if (d.get<u32>() != p->epoch) continue;
        if (m.type == M_STATE) {
            const s64 clock = d.get<s64>();
            const std::vector<u8> packed = d.block();
            std::vector<u8> st;
            if (!d.ok || !unpack(packed.data(), packed.size(), st) || !p->m.set_state(st)) {
                no(m.from, "The two consoles have different versions of the program."), free_port(*p);
                continue;
            }
            p->m.a->s.clock_base = clock, p->m.a->s.clock_from = gba_now(*p->m.a);
            text = p->who + " is on port " + std::to_string(p - port + 1) + ".";
            start(*p, false);
        } else if (m.type == M_BAD && p->on) {
            p->epoch++, start(*p, true);  // (what it says from now on is of the new start)
        }
    }
    for (Port &p : port)
        if (p.peer >= 0 && !net.alive(p.peer)) text = p.who + " left.", free_port(p);
}

void JoyPorts::run(int n, u64 t) {
    if (there(n)) gba_run_to(*in->port[n].m.a, in->port[n].zero + t);
}
int JoyPorts::command(int n, u64 t, const u8 *out, int size, u8 *answer) {
    if (!there(n) || size < 1 || size > 5) return 0;
    In::Port &p = in->port[n];
    t = std::max(t, in->t);
    gba_run_to(*p.m.a, p.zero + t);
    Put q;
    q << t << (u8)size;
    q.v.insert(q.v.end(), out, out + size);
    p.log.insert(p.log.end(), q.v.begin(), q.v.end());
    return joy_command(*p.m.a, out, size, answer);
}
void JoyPorts::field(u64 t) {
    if (!is_open()) return;
    static s16 none[4096];
    in->t = std::max(in->t, t);
    for (In::Port &p : in->port) {
        if (!p.on) continue;
        gba_run_to(*p.m.a, p.zero + in->t);
        gba_audio(*p.m.a, none, 2048);
        Put q;
        q << p.used << in->t << (++p.chunks % 64 ? (u64)0 : p.m.sum());
        q.v.insert(q.v.end(), p.log.begin(), p.log.end());
        in->net.send(p.peer, M_CHUNK, q.v);
        p.log.clear();
    }
    in->messages();
    for (In::Port &p : in->port)  // the next field's buttons
        if (p.on) p.used = p.keys, gba_keys(*p.m.a, p.used);
    in->net.poll();
}

}  // namespace gbx
