// gsp::Gpu: GPU access rights, the interrupt relay queue, GX commands and framebuffer swaps.
// GX commands run asynchronously on the GPU (host main) thread, which signals their interrupts.
#include <condition_variable>
#include <deque>
#include <sys/stat.h>

#include "../cheats.h"
#include "../gpu_iface.h"
#include "../loader.h"
#include "../service.h"
#include "../trace.h"
#include "services.h"

namespace kernel {

enum Irq { PSC0 = 0, PSC1 = 1, PDC0 = 2, PDC1 = 3, PPF = 4, P3D = 5, DMA = 6 };

namespace {
struct GspState {
    std::shared_ptr<SharedMem> shm;
    std::shared_ptr<Event> irq_event[4];
    bool registered[4] = {};
    u32 rights_thread = 0;
    u32 next_thread = 0;
    // LCD registers: what is on screen
    FramebufferInfo fb[2] = {};
    struct Lcd { u32 left[2], right[2], select; } lcd[2] = {};  // each screen's two buffers per eye (physical) and which is shown
    // GX queue (guarded by its own mutex: the GPU thread consumes it without the kernel lock)
    std::mutex qm;
    std::condition_variable qcv;
    std::deque<std::array<u32, 8>> queue;
    int busy = 0;
};
GspState gsp;
std::mutex fb_mutex;
}  // namespace

static u32 shm_base() { return gsp.shm ? gsp.shm->backing : 0; }

// (kernel lock held)
static void signal_irq_now(Irq id);
static void signal_irq(Irq id) {
    run_when_quiescent([id] { signal_irq_now(id); });
}

static u32 irqs_given[8];
static void signal_irq_now(Irq id) {
    trace::mark(trace::IRQ, id);
    irqs_given[id & 7]++;
    u32 base = shm_base();
    if (!base) return;
    bool pdc = id == PDC0 || id == PDC1;
    for (u32 t = 0; t < 4; t++) {
        if (!gsp.registered[t] || !gsp.irq_event[t]) continue;
        if (!pdc && t != gsp.rights_thread) continue;
        u32 q = base + t * 0x40;
        u8 index = r8(q), n = r8(q + 1), flags = r8(q + 3);
        if (pdc && (flags & 1)) continue;
        if (pdc && n >= 0x20) {
            w32(q + 4 + (id == PDC0 ? 0 : 4), r32(q + 4 + (id == PDC0 ? 0 : 4)) + 1);
            continue;
        }
        if (n >= 0x34) {
            w8(q + 2, 1);
            continue;
        }
        u8 next = (u8)((index + n) % 0x34);
        w8(q + 0xC + next, (u8)id);
        w8(q + 1, n + 1);
        gsp.irq_event[t]->signal();
    }
}

// GSP shows a framebuffer by writing the LCD's registers for one of its two buffers and selecting it (SetBufferSwap, and the shared-memory
// block at a VBlank). A change of what a screen shows is the game's swap, which a 3DS's screens take at the next VBlank (gsp_swaps); games
// that write those registers themselves swap in write_hw_regs, counted the same way. (fb_mutex held)
static u32 swap_count[2];
static unsigned swapped;  // the screens swapped since the last VBlank
static void lcd_record(int screen, u32 select, u32 left, u32 right) {
    auto &l = gsp.lcd[screen];
    const u32 paddr = mem::vaddr_to_paddr(left);
    if (l.select != (select & 1) || l.left[select & 1] != paddr) swapped |= 1u << screen;
    l.select = select & 1;
    l.left[l.select] = paddr;
    l.right[l.select] = mem::vaddr_to_paddr(right);
}

u32 gsp_swaps(int screen) {
    std::lock_guard<std::mutex> lk(fb_mutex);
    return swap_count[screen & 1];
}

// framebuffer update from the shared memory (at VBlank), like the GSP module does
static void update_framebuffer(int screen) {
    u32 base = shm_base();
    if (!base) return;
    u32 info = base + 0x200 + gsp.rights_thread * 0x80 + screen * 0x40;
    u8 idx = r8(info), dirty = r8(info + 1);
    if (!dirty) return;
    w8(info + 1, 0);
    u32 fbi = info + 4 + (idx & 1) * 0x1C;
    std::lock_guard<std::mutex> lk(fb_mutex);
    FramebufferInfo &f = gsp.fb[screen];
    static u32 logged;
    if (f.format != r32(fbi + 16) || f.stride != r32(fbi + 12) || (f.addr_left != r32(fbi + 4) && logged++ < 30))
        VLOG("[gsp] screen %d framebuffer %08x stride %x format %x\n", screen, r32(fbi + 4), r32(fbi + 12), r32(fbi + 16));
    f.addr_left = r32(fbi + 4);
    f.addr_right = r32(fbi + 8);
    f.stride = r32(fbi + 12);
    f.format = r32(fbi + 16);
    f.valid = f.addr_left != 0;
    lcd_record(screen, r32(fbi), f.addr_left, f.addr_right);
}

// A service wrote guest memory the GPU may read: tell the GPU thread, in order with the GX commands.
void gsp_cpu_wrote(u32 vaddr, u32 size) {
    std::array<u32, 8> c{0xFFu, vaddr, size};
    std::lock_guard<std::mutex> lk(gsp.qm);
    gsp.queue.push_back(c);
    gsp.busy++;
}

// Queued so the GPU thread sees it in order with the GX commands. A real GPU doesn't see what's still in the CPU's cache, and the renderer only
// checks a texture for changes when told, so every way a game can do this counts: GSP's calls, GX's, and the kernel's own.
void gsp_cache_op(u32 vaddr, u32 size, bool cpu_will_read) {
    VLOG("[gsp] cache %s %08x %x\n", cpu_will_read ? "invalidate" : "flush", vaddr, size);
    if (!size) return;
    std::array<u32, 8> c{cpu_will_read ? 0xFEu : 0xFFu, vaddr, size};
    std::lock_guard<std::mutex> lk(gsp.qm);
    gsp.queue.push_back(c);
    gsp.busy++;
}

FramebufferInfo gsp_framebuffer(int screen) {
    std::lock_guard<std::mutex> lk(fb_mutex);
    return gsp.fb[screen];
}

// game T gives up on the GPU after half a second (nngxSetTimeout, called once at start-up) and goes on to its next command list while
// the last one is still running, which leaves both stuck for good, frozen on whatever was on screen. A 3DS never takes that long; a busy moment
// here can. With a timeout that never ends the game just waits. game L does the same after 5 seconds, as does game M5; game M4 has the code too.
// Never zero, though that means "no timeout" to the SDK: its wait reads the timeout twice, once to see that there is one and once to compare, and a
// zero that comes in between ends the wait at once. A game that sets its timeout on every frame came to that now and then, and froze.
// The timeout's place is found in whatever code is loaded (an update's too), so every game with nngxSetTimeout gets this: on the nine it finds
// exactly the four addresses that were listed here by hand.
static void no_gpu_timeout() {
    static u32 state = ~0u;
    if (state == ~0u) {
        // nngxSetTimeout: ldr r3, =state; str r2, [r3, #0x170]!; add r3, r3, #8; stm r3, {r0, r1}; bx lr; then the literal
        static const u32 code[] = {0xE59F300C, 0xE5A32170, 0xE2833008, 0xE8830003, 0xE12FFF1E};
        state = 0;
        for (u32 a = g_game.text_addr; !state && a + 24 <= g_game.text_addr + g_game.text_size; a += 4) {
            u32 i = 0;
            while (i < 5 && r32(a + i * 4) == code[i]) i++;
            if (i == 5) state = r32(a + 20);
        }
        if (state) LOG("[gsp] nngxSetTimeout keeps its timeout at %08x: kept from running out\n", state + 0x178);
    }
    if (!state || !(r32(state + 0x178) | r32(state + 0x17c))) return;
    w32(state + 0x17c, 0x7FFFFFFF);  // (the high word first: at no moment is it shorter than what the game set)
    w32(state + 0x178, 0xFFFFFFFF);
}

// Whether a VBlank now would find a game that makes a frame at each of them with this one not done yet (frontend: it waits a little for
// it). A game at 30 has nothing new at every other VBlank and is left alone: it is one of 60 for a second after two in a row that had it.
static int makes_60;  // (the host's thread that gives the VBlanks)
static bool had_picture;
int gsp_pace() { return !makes_60 ? 0 : had_picture ? 1 : 2; }
static bool new_picture() {  // (kernel lock held) the top screen's
    const u32 base = shm_base();
    if (base && r8(base + 0x200 + gsp.rights_thread * 0x80 + 1)) return true;
    std::lock_guard<std::mutex> lk(fb_mutex);
    return swapped & 1;
}
bool gsp_frame_late(bool *works) {
    if (!makes_60) return false;
    {
        std::lock_guard<std::mutex> lk(gsp.qm);
        *works = gsp.busy > 0;
    }
    Lock lk(kmutex);
    *works |= !guest_idle();
    return !new_picture();
}

void gsp_frame_boundary();
void gsp_vblank() {
    gsp_frame_boundary();
    cheats::tick(hid_buttons());  // (before the game hears of the VBlank: its frame reads what they wrote)
    Lock lk(kmutex);
    no_gpu_timeout();
    update_framebuffer(0);
    update_framebuffer(1);
    {
        std::lock_guard<std::mutex> fl(fb_mutex);
        for (int s = 0; s < 2; s++) swap_count[s] += swapped >> s & 1;
        static bool before;
        const bool now = swapped & 1;
        makes_60 = now && before ? 60 : std::max(makes_60 - 1, 0), before = had_picture = now;
        swapped = 0;
    }
    signal_irq(PDC0);
    signal_irq(PDC1);
    schedule_async();
}


bool gsp_gx_pending() {
    std::lock_guard<std::mutex> lk(gsp.qm);
    return !gsp.queue.empty();
}

static u32 va2pa(u32 va) { return mem::vaddr_to_paddr(va); }

GxStats gx_stats;

// ---- GX dumps for the GPU replay tool: RECOMP_DUMP=<frame> dumps the GX work of that frame
static u64 dump_frame = ~0ull, cur_frame;
static int dump_state, dump_frames_left;  // 0 idle, 1 armed (waiting for first op), 2 recording
static FILE *dump_ops;
static std::string dump_dir;

static void dump_write(const std::string &path, u32 va, u32 size) {
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return;
    fwrite(gptr(va), 1, size, f);
    fclose(f);
}

static void dump_begin() {
    dump_dir = "dump_" + std::to_string(cur_frame);
    mkdir(dump_dir.c_str(), 0755);
    dump_write(dump_dir + "/fcram.bin", mem::LINEAR_BASE, mem::LINEAR_SIZE);
    dump_write(dump_dir + "/vram.bin", mem::VRAM_BASE, mem::VRAM_SIZE);
    gpu::save_state((dump_dir + "/gpustate.bin").c_str());
    dump_ops = fopen((dump_dir + "/ops.txt").c_str(), "w");
    dump_state = 2;
    dump_frames_left = 3;  // this frame and the next two, so the frame's own display transfer is included
    LOG("[gsp] dumping frame %llu to %s\n", (unsigned long long)cur_frame, dump_dir.c_str());
}

void gsp_frame_boundary() {
    cur_frame++;
    if (dump_frame == ~0ull) {
        const char *d = getenv("RECOMP_DUMP");
        dump_frame = d ? strtoull(d, nullptr, 10) : ~1ull;
    }
    if (dump_state == 2 && --dump_frames_left == 0) {
        for (int s = 0; s < 2; s++) {
            FramebufferInfo f = gsp_framebuffer(s);
            fprintf(dump_ops, "present %x %d %d %x %x\n", mem::vaddr_to_paddr(f.addr_left), 240, s ? 320 : 400, f.stride,
                    f.format);
        }
        fclose(dump_ops);
        dump_state = 0;
        LOG("[gsp] dump done\n");
    }
    if (cur_frame == dump_frame) dump_state = 1;
}

volatile bool gx_hold;
// (the frontend) the GPU's thread has something else to do between two commands: the screens' picture, at a VBlank. It waited until the game had
// no command left, and came later the busier the game was: as much later as those took (2026-12-28)
std::atomic<bool> gx_break{false};

// One eye. A game may draw the top screen twice a frame, once for each eye, and send each to its own LCD buffer, even with the 3D
// slider at 0, where both passes are the same picture (one racing game: 230 draws twice, 30 frames a second on a Switch 1 where one
// pass leaves time for 60, 2026-12-09). Only the left buffer is ever shown here. So, when asked to (gsp_set_one_eye), once a game has
// for 8 frames in a row sent the same colour buffer first to an LCD buffer the top screen shows and then to one it never shows, the draws into that
// buffer between the two are left out, and the second transfer with them. The lists are still read, so the state they set is as the
// game left it. A frame that doesn't end as expected (the transfer after the undrawn pass isn't the right eye's) is drawn after all
// (eye_redraw) and the 8 frames are asked for again; one that can't be, or the fifth within 10 s, stops it for 2 s (eye_wrong).
// Which pass comes first makes no difference: the one left out is the one that ends in the buffer never shown.
// On for every game unless turned off, so it must not take for a second eye what isn't one:
// - the two passes must be alike: at least 8 draws in the second, and neither more than twice the other (a copy of the finished
//   picture for an effect has no draws of its own; a small extra pass has few). A pass is counted from the last transfer
//   out of any part of the buffer, not only from its start: one game draws the bottom screen in the middle of the same buffer, and its
//   50 draws counted as the first eye's made no pair of a quiet place (89 draws and 39), where both eyes were then drawn (2026-12-20);
// - the buffer never shown must not be read as a texture: one draw with a texture in it, and One eye is off until the game ends
//   (a game that keeps the last picture for a blur or a screen within the screen).
static struct {
    bool on;
    bool after_left;  // the last transfer was to a left-eye buffer
    bool skipping;    // this pass's draws are being left out
    u32 src, dims;    // that transfer's input
    u32 streak;       // frames in a row that fit
    u64 hold_until;   // (cur_frame) not before, after a frame that didn't fit
    u64 skipped;
    u32 left_out, drawn;  // second passes since the last report, and when that was
    u64 told_at;
    u32 pair_src;  // the colour buffer whose two passes were last seen
    u32 mark, first_draws;  // gpu::g_color_draws at the last transfer from src, and the draws of the pass that was shown
    bool never;  // the buffer never shown was read as a texture: off for this game
    // The pass being left undrawn: its lists, to draw them after all if it turns out not to be the second eye's (eye_redraw). An area
    // change in one game drew a pass of 44 draws after one of 93 into the same buffer, sent to the screen in part: that frame came out
    // with half the ground missing, the sea under it showing, at every change of area (Switch 1, 2026-12-16).
    struct List {
        u32 addr, size, sum;
    };
    std::vector<List> lists;
    u64 wrong_at;  // passes left undrawn that weren't a second eye: when the first of the last few was, and how many
    u32 wrong;
    bool exact;  // nothing but lists and transfers since the pass's first list: drawn again, it comes out as the game drew it
    u32 redrawn;
} eye;

static u32 list_sum(u32 va, u32 size) {
    const u8 *p = (const u8 *)gptr(va);
    u32 h = 2166136261u;
    for (u32 i = 0; p && i < size; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

// The pass left undrawn wasn't the second eye's: its lists again, from the state they started from, every draw drawn this time,
// and then the state as they left it. Not when anything else came between them (a fill, a copy) or a list changed since.
static bool eye_redraw() {
    if (!eye.exact || eye.lists.empty()) {
        LOG("[gsp] one eye: that pass can't be drawn after all (%s): this frame lacks it\n", eye.lists.empty() ? "no lists" : "a fill or a copy between its lists");
        return false;
    }
    for (const auto &l : eye.lists)
        if (list_sum(l.addr, l.size) != l.sum) {
            LOG("[gsp] one eye: that pass can't be drawn after all (a list of it changed): this frame lacks it\n");
            return false;
        }
    gpu::keep_state(1);
    gpu::restore_state(0);
    const u32 counted = gpu::g_count_draws_color;
    gpu::g_count_draws_color = 0;
    gpu::g_skip_draws_color = 0;
    gpu::g_only_draws_color = eye.src;  // (the lists' draws into other targets were drawn the first time)
    for (const auto &l : eye.lists) {
        gpu::process_command_list(va2pa(l.addr), l.size);
#ifdef __WIIU__
        gpu::gx2_finish_list();
#endif
    }
    gpu::g_only_draws_color = 0;
    gpu::g_count_draws_color = counted;
    gpu::restore_state(1);
    if (eye.redrawn++ < 8) LOG("[gsp] one eye: the pass drawn after all (%zu lists)\n", eye.lists.size());
    return true;
}

// After a wrong guess. It used to stop for 2 s each time: in one game every change of area could be one, and the 2 s of both eyes drawn
// were a drop in speed at each (Switch 1, 2026-12-20). The frame itself is right when its pass could be drawn after all.
static void eye_wrong(bool drawn) {
    if (cur_frame >= eye.wrong_at + 600) eye.wrong_at = cur_frame, eye.wrong = 0;
    const bool stop = ++eye.wrong > 4 || !drawn;
    if (stop) eye.hold_until = cur_frame + 120, eye.wrong = 0;
    eye.streak = 0;
    LOG("[gsp] one eye: %s\n", stop ? "off for 2 s" : "goes on once 8 frames fit again");
}
void gsp_set_one_eye(bool on) { eye.on = on; }
static bool g_new_3ds;
void set_new_3ds(bool on) { g_new_3ds = on; }
bool new_3ds() { return g_new_3ds; }

// What a transfer's output is to the top screen: 1 the buffer it shows (the left eye's), 2 one it never shows: the right eye's, or one
// that no LCD address seen so far is in (the game above gives the LCD its left buffer for both eyes while the slider is at 0, and
// still fills a second one). 0 while too little has been seen to tell, and for a buffer of the bottom screen's: a game that draws the top
// screen and then the bottom one in the same colour buffer had the bottom taken for a second eye where both had about as many draws, and
// left on its last picture (2026-12-20). (fb_mutex taken here)
int gsp_eye_of(u32 out_paddr, u32 size) {
    static std::vector<u32> had[2];  // the (left-eye) addresses each LCD has had
    std::lock_guard<std::mutex> lk(fb_mutex);
    for (int s = 0; s < 2; s++)
        for (u32 a : gsp.lcd[s].left)
            if (a && std::find(had[s].begin(), had[s].end(), a) == had[s].end() && had[s].size() < 32) had[s].push_back(a);
    if (had[0].empty()) return 0;
    for (int s = 0; s < 2; s++)
        for (u32 a : had[s])
            if (a >= out_paddr && a - out_paddr < size) return s ? 0 : 1;
    return 2;
}

static int eye_of(u32 out_paddr, u32 out_dims, u32 flags) {
    const u32 fmt = (flags >> 12) & 7, bpp = fmt == 0 ? 4 : fmt == 1 ? 3 : 2;
    return gsp_eye_of(out_paddr, (out_dims & 0xffff) * (out_dims >> 16) * bpp);
}

// (GPU thread) executes queued GX commands
void gsp_process_gx() {
    for (;;) {
        std::array<u32, 8> c;
        {
            std::lock_guard<std::mutex> lk(gsp.qm);
            // a busy game keeps this queue from ever emptying, and the system won't wait long for the GPU thread to let go of GX2
            if (gsp.queue.empty() || gx_hold || gx_break) return;
            c = gsp.queue.front();
            gsp.queue.pop_front();
        }
        std::vector<Irq> irqs;
        if (dump_state == 1) dump_begin();
        if (dump_state == 2) {
            switch (c[0] & 0xFF) {
            case 1: fprintf(dump_ops, "cmdlist %x %x\n", va2pa(c[1]), c[2]); break;
            case 2:
                if (c[1]) fprintf(dump_ops, "fill %x %x %x %x\n", va2pa(c[1]), va2pa(c[1]) + (c[3] - c[1]), c[2], c[7] & 0xFFFF);
                if (c[4]) fprintf(dump_ops, "fill %x %x %x %x\n", va2pa(c[4]), va2pa(c[4]) + (c[6] - c[4]), c[5], c[7] >> 16);
                break;
            case 3: fprintf(dump_ops, "transfer %x %x %x %x %x\n", va2pa(c[1]), va2pa(c[2]), c[3], c[4], c[5]); break;
            case 4: fprintf(dump_ops, "copy %x %x %x %x %x %x\n", va2pa(c[1]), va2pa(c[2]), c[3], c[4], c[5], c[6]); break;
            }
        }
        // where this thread's time goes, by kind of command (a line every 10 s)
        static u64 kind_ns[7], after_ns, told_frame;
        static u32 kind_n[7];
        const u32 kind = std::min<u32>(c[0] & 0xFF, 6);
        const u64 k0 = real_ns();
        switch (c[0] & 0xFF) {
        case 0x00:  // RequestDma(src, dst, size)
            if (eye.skipping && !eye.lists.empty()) eye.exact = false;
            gpu::dma_reading(va2pa(c[1]), va2pa(c[2]), c[3]);
            memmove(gptr(c[2]), gptr(c[1]), c[3]);
            if (u32 pa = va2pa(c[2])) gpu::dma_written(pa, c[3]);
            irqs.push_back(DMA);
            break;
        case 0x01: {  // SubmitGpuCommandList(addr, size, flags)
            const u64 t0 = kMeasure ? real_ns() : 0;
            gpu::g_skip_draws_color = eye.skipping ? eye.src : 0;
            if (eye.skipping) eye.lists.push_back({c[1], c[2], list_sum(c[1], c[2])});
            gpu::process_command_list(va2pa(c[1]), c[2]);
            gpu::g_skip_draws_color = 0;
#ifdef __WIIU__
            gpu::gx2_finish_list();
#endif
            gx_stats.cmdlists++;
            if (kMeasure) gx_stats.gpu_ns += real_ns() - t0;
            irqs.push_back(P3D);
            break;
        }
        case 0x02: {  // MemoryFill
            if (eye.skipping && !eye.lists.empty()) eye.exact = false;
            u32 s1 = c[1], v1 = c[2], e1 = c[3], s2 = c[4], v2 = c[5], e2 = c[6];
            u32 ctl1 = c[7] & 0xFFFF, ctl2 = c[7] >> 16;
            if (s1) gpu::memory_fill(va2pa(s1), va2pa(s1) + (e1 - s1), v1, ctl1);
            if (s2) gpu::memory_fill(va2pa(s2), va2pa(s2) + (e2 - s2), v2, ctl2);
            if (s1 && s2) irqs.push_back(PSC0);
            else if (s1) irqs.push_back(PSC0);
            else if (s2) irqs.push_back(PSC1);
            break;
        }
        case 0x03: {  // DisplayTransfer
            gx_stats.transfers++;
            const u32 src = va2pa(c[1]), dst = va2pa(c[2]);
            bool drop = false;
            if (eye.on && !eye.never && gpu::g_watch_tex_hit) {
                eye.never = true, eye.after_left = eye.skipping = false;
                gpu::g_watch_tex_lo = gpu::g_count_draws_color = 0;
                LOG("[gsp] one eye: the game reads the buffer the top screen never shows as a texture: off for this game\n");
            }
            if (eye.on && !eye.never) {
                const int which = eye_of(dst, c[4], c[5]);
                const u32 pass_draws = gpu::g_color_draws - eye.mark;  // (of the pass this transfer ends, if it is from eye.src)
                if (eye.after_left && which == 2 && src == eye.src && c[3] == eye.dims) {
                    const bool alike = pass_draws >= 8 && pass_draws <= 2 * eye.first_draws && eye.first_draws <= 2 * pass_draws;
                    if (!alike) {
                        if (eye.skipping) {
                            LOG("[gsp] one eye: a pass of %u draws left undrawn after one of %u: not a second eye\n", pass_draws, eye.first_draws);
                            eye_wrong(eye_redraw());
                        }
                        eye.streak = 0;
                    } else if (eye.skipping) {
                        drop = true;
                        const u32 fmt = (c[5] >> 12) & 7, size = (c[4] & 0xffff) * (c[4] >> 16) * (fmt == 0 ? 4 : fmt == 1 ? 3 : 2);
                        gpu::g_watch_tex_lo = dst, gpu::g_watch_tex_hi = dst + size;
                        if (!eye.skipped++) LOG("[gsp] one eye: the top screen's second pass (colour buffer %08x) isn't drawn from here on\n", src);
                        eye.left_out++;
                    } else {
                        eye.streak++;
                        eye.drawn++;
                    }
                    eye.pair_src = src;
                    gpu::g_count_draws_color = src, eye.mark = gpu::g_color_draws;
                    if (cur_frame >= eye.told_at + 600 && rt_log_level() >= LOG_DETAILED) {
                        LOG("[gsp] one eye: second passes left undrawn %u, drawn %u, since the last such line\n", eye.left_out, eye.drawn);
                        eye.left_out = eye.drawn = 0, eye.told_at = cur_frame;
                    }
                    eye.after_left = eye.skipping = false;
                } else {
                    if (eye.skipping) {  // the pass left out wasn't the right eye's after all: drawn now, if it can be
                        LOG("[gsp] one eye: a pass left undrawn ended in a transfer %08x -> %08x, not the right eye's\n", src, dst);
                        eye_wrong(eye_redraw());
                    }
                    // (a transfer from another buffer in between is another screen's: the racing game sends the bottom screen's, the
                    // left eye's and the right eye's, each frame; only the same buffer sent twice with no second eye ends the run)
                    if (eye.after_left && src == eye.src) eye.streak = 0;
                    // (another screen's picture out of the middle of the same buffer: its draws are no part of the next pass)
                    if (eye.pair_src && src > eye.pair_src && src - eye.pair_src < (eye.dims & 0xffff) * (eye.dims >> 16) * 4) eye.mark = gpu::g_color_draws;
                    eye.after_left = eye.skipping = false;
                    if (which == 1) {
                        // (the draws counted are those into the buffer whose two passes were last seen, or with none seen yet this
                        // one's; another buffer sent to the top screen in between, as the racing game does now and then, changes nothing)
                        if (!eye.pair_src) gpu::g_count_draws_color = src, eye.mark = gpu::g_color_draws, eye.first_draws = 0;
                        else if (src == eye.pair_src) eye.first_draws = pass_draws, eye.mark = gpu::g_color_draws;
                        eye.after_left = true, eye.src = src, eye.dims = c[3];
                        eye.skipping = src == eye.pair_src && eye.streak >= 8 && cur_frame >= eye.hold_until;
                        if (eye.skipping) {
                            gpu::keep_state(0);
                            eye.lists.clear();
                            eye.exact = true;
                        }
                    }
                }
            }
            if (!drop) gpu::display_transfer(src, dst, c[3], c[4], c[5]);
            irqs.push_back(PPF);
            break;
        }
        case 0x04:  // TextureCopy
            if (eye.skipping && !eye.lists.empty()) eye.exact = false;
            gpu::texture_copy(va2pa(c[1]), va2pa(c[2]), c[3], c[4], c[5], c[6]);
            irqs.push_back(PPF);
            break;
        case 0x05:  // FlushCacheRegions: up to three of address, size
            for (u32 i = 1; i + 1 < 8; i += 2)
                if (u32 pa = c[i + 1] ? va2pa(c[i]) : 0) gpu::invalidate_memory(pa, c[i + 1]);
            break;
        case 0xFF:  // (ours) the CPU wrote this range
            if (u32 pa = va2pa(c[1])) gpu::invalidate_memory(pa, c[2]);
            break;
        case 0xFE:  // (ours) the CPU is about to read this range
            if (u32 pa = va2pa(c[1])) {
                gpu::invalidate_memory(pa, c[2]);
#ifdef __WIIU__
                gpu::gx2_cpu_will_read(pa, c[2]);
#endif
            }
            break;
        default:
            LOG("[gsp] unknown GX command %08x\n", c[0]);
        }
        const u64 k1 = real_ns();
        if (trace::on.load(std::memory_order_relaxed)) trace::add(trace::GX, c[0] == 0xFF ? 6 : c[0] == 0xFE ? 7 : c[0] & 7, 0, k0, k1);
        kind_ns[kind] += k1 - k0, kind_n[kind]++;
        if (cur_frame >= told_frame + 600 && rt_log_level() >= LOG_DETAILED) {
            LOG("[gsp] GPU thread, since the last such line (ms, and how many): lists %llu (%u), of that in draws %llu; fills %llu (%u); "
                "transfers %llu (%u); texture copies %llu (%u); DMA %llu (%u); cache flushes %llu (%u); other %llu (%u); after each, "
                "the lock and the interrupts %llu\n",
                (unsigned long long)(kind_ns[1] / 1000000), kind_n[1], (unsigned long long)(gpu::g_draw_ns / 1000000),
                (unsigned long long)(kind_ns[2] / 1000000), kind_n[2], (unsigned long long)(kind_ns[3] / 1000000), kind_n[3],
                (unsigned long long)(kind_ns[4] / 1000000), kind_n[4], (unsigned long long)(kind_ns[0] / 1000000), kind_n[0],
                (unsigned long long)(kind_ns[5] / 1000000), kind_n[5], (unsigned long long)(kind_ns[6] / 1000000), kind_n[6],
                (unsigned long long)(after_ns / 1000000));
            for (auto &v : kind_ns) v = 0;
            for (auto &v : kind_n) v = 0;
            after_ns = 0, gpu::g_draw_ns = 0, told_frame = cur_frame;
        }
        struct After {
            u64 t0, *sum;
            ~After() { *sum += real_ns() - t0; }
        } after_timer{k1, &after_ns};
        Lock lk(kmutex, std::defer_lock);
        {
            trace::Timer waited(trace::LOCK);
            lk.lock();
        }
        if ((c[0] & 0xFF) == 0x04) {
            // Texture copies complete late: game M1 hangs after the title screen otherwise
            // (the same workaround as Citra's delay_texture_copy_completion).
            add_timeout(now_ns() + 1000000, [] { signal_irq(PPF); });
            irqs.clear();
        }
        for (Irq i : irqs) signal_irq(i);
        {
            std::lock_guard<std::mutex> ql(gsp.qm);
            gsp.busy--;
        }
        schedule_async();
    }
}

void frontend_wake();

struct GspGpu : Service {
    using Service::Service;
    // GSP's register offsets count from 0x1EB00000: the LCDs' framebuffer registers are at 0x400400 (top screen) and 0x400500 (bottom)
    void write_hw_regs(u32 reg, u32 size, u32 src) {
        static u32 logged;
        if (g_verbose && reg < 0x400600 && reg + size > 0x400400 && logged++ < 40) VLOG("[gsp] LCD registers %x+%x: %08x %08x\n", reg, size, r32(src), size > 4 ? r32(src + 4) : 0);
        std::lock_guard<std::mutex> lk(fb_mutex);
        for (u32 i = 0; i < size; i += 4) {
            const u32 v = r32(src + i);
            for (int s = 0; s < 2; s++) {
                auto &l = gsp.lcd[s];
                FramebufferInfo &f = gsp.fb[s];
                const u32 select = l.select, shown = l.left[l.select];
                switch (reg + i - (0x400400 + s * 0x100)) {
                case 0x68: l.left[0] = v; break;
                case 0x6C: l.left[1] = v; break;
                case 0x94: l.right[0] = v; break;
                case 0x98: l.right[1] = v; break;
                case 0x78: l.select = v & 1; break;
                case 0x70: f.format = v; continue;
                case 0x90: f.stride = v; continue;
                default: continue;
                }
                if (l.select != select || l.left[l.select] != shown) swapped |= 1u << s;  // as lcd_record counts it
                f.addr_left = mem::paddr_to_vaddr(l.left[l.select]);
                f.addr_right = mem::paddr_to_vaddr(l.right[l.select]);
                f.valid = f.addr_left != 0;
            }
        }
    }
    void handle(IPC &ipc) override {
        switch (ipc.cmd()) {
        case 0x0001:  // WriteHWRegs(reg, size, static buffer)
            write_hw_regs(ipc[1], ipc[2], ipc[4]);
            ipc.ok();
            break;
        case 0x0002:  // WriteHWRegsWithMask
            write_hw_regs(ipc[1], ipc[2], ipc[4]);
            ipc.ok();
            break;
        case 0x0004: {  // ReadHWRegs(reg, size) -> static buffer 0
            u32 size = ipc[2];
            u32 dst = ipc.static_buffer(0);
            memset(gptr(dst), 0, size);
            ipc.ok(1, 2);
            ipc.static_desc(2, 0, size);
            break;
        }
        case 0x0005: {  // SetBufferSwap(screen, FrameBufferInfo)
            u32 screen = ipc[1];
            std::lock_guard<std::mutex> lk(fb_mutex);
            FramebufferInfo &f = gsp.fb[screen & 1];
            f.addr_left = ipc[3];
            f.addr_right = ipc[4];
            f.stride = ipc[5];
            f.format = ipc[6];
            f.valid = true;
            lcd_record(screen & 1, ipc[2], ipc[3], ipc[4]);
            ipc.ok();
            break;
        }
        case 0x0008:    // FlushDataCache(addr, size, process)
        case 0x0009:    // InvalidateDataCache
        case 0x001F:    // StoreDataCache
            gsp_cache_op(ipc[1], ipc[2], ipc.cmd() == 0x0009);
            ipc.ok();
            break;
        case 0x000B:  // SetLcdForceBlack
        case 0x0010:  // SetAxiConfigQoSMode
        case 0x0016:  // AcquireRight
        case 0x0017:  // ReleaseRight
        case 0x0019:  // SaveVramSysArea
        case 0x001A:  // RestoreVramSysArea
        case 0x001E:  // SetInternalPriorities
            ipc.ok();
            break;
        case 0x000C:  // TriggerCmdReqQueue
            trigger(ipc);
            ipc.ok();
            break;
        case 0x0013: {  // RegisterInterruptRelayQueue(flags, event handle)
            auto ev = get<Event>(ipc[3]);
            u32 tid = gsp.next_thread++ & 3;
            gsp.irq_event[tid] = ev;
            gsp.registered[tid] = true;
            if (!gsp.shm) {
                gsp.shm = std::make_shared<SharedMem>();
                gsp.shm->name = "GSP";
                gsp.shm->size = 0x1000;
                gsp.shm->backing = mem::hle_alloc(0x1000);
            }
            if (tid == 0) gsp.rights_thread = 0;
            ipc.result(tid == 0 ? 0x2A07 : 0, 2, 2);
            ipc.set(2, tid);
            ipc.handles(3, {gsp.shm});
            break;
        }
        case 0x0014:  // UnregisterInterruptRelayQueue
            ipc.ok();
            break;
        case 0x0018: {  // ImportDisplayCaptureInfo
            ipc.ok(9);
            for (int s = 0; s < 2; s++) {
                FramebufferInfo f = gsp_framebuffer(s);
                ipc.set(2 + s * 4, f.addr_left);
                ipc.set(3 + s * 4, f.addr_right);
                ipc.set(4 + s * 4, f.format);
                ipc.set(5 + s * 4, f.stride);
            }
            break;
        }
        default:
            unimplemented(ipc);
        }
    }
    void trigger(IPC &ipc) {
        u32 base = shm_base();
        if (!base) return;
        u32 cb = base + 0x800 + gsp.rights_thread * 0x200;
        for (;;) {
            u32 hdr = r32(cb);
            u32 index = hdr & 0xFF, n = (hdr >> 8) & 0xFF;
            if (!n) break;
            if ((hdr >> 24) & 0xFF) {  // should stop
                w32(cb, (hdr & 0xFF00FFFF) | (1 << 16));
                break;
            }
            std::array<u32, 8> c;
            for (int i = 0; i < 8; i++) c[i] = r32(cb + 0x20 + index * 0x20 + 4 * i);
            n--;
            index = (index + 1) % 0xF;
            w32(cb, (hdr & 0xFFFF0000) | (n << 8) | index);
            {
                std::lock_guard<std::mutex> lk(gsp.qm);
                gsp.queue.push_back(c);
                gsp.busy++;
            }
            if (g_verbose >= 2) LOG("[gsp] GX %08x %08x %08x %08x\n", c[0], c[1], c[2], c[3]);
        }
        frontend_wake();
    }
};

// (kernel lock held) for a game that stands still: what is between it and the GPU
void gsp_describe() {
    const u32 base = shm_base();
    if (!base) return;
    const u32 irqs = r32(base + gsp.rights_thread * 0x40), cmds = r32(base + 0x800 + gsp.rights_thread * 0x200);
    std::lock_guard<std::mutex> lk(gsp.qm);
    LOG("[gsp] interrupts the game hasn't taken %u (from %u, lost %u, flags %u); its commands not sent %u (state %u, stop %u); for the GPU's thread %zu, "
        "not done %d%s%s\n",
        irqs >> 8 & 0xff, irqs & 0xff, irqs >> 16 & 0xff, irqs >> 24, cmds >> 8 & 0xff, cmds >> 16 & 0xff, cmds >> 24, gsp.queue.size(), gsp.busy,
        gx_hold ? ", held" : "", gx_break ? ", a picture first" : "");
    static u32 last[4];
    u32 now[4] = {irqs_given[P3D], irqs_given[PPF], irqs_given[PSC0] + irqs_given[PSC1], irqs_given[DMA]};
    LOG("[gsp] interrupts given since the last such line: lists %u, transfers %u, fills %u, copies of memory %u\n", now[0] - last[0], now[1] - last[1],
        now[2] - last[2], now[3] - last[3]);
    memcpy(last, now, sizeof last);
}

void register_gsp() {
    register_service(std::make_shared<GspGpu>("gsp::Gpu"));
}

}  // namespace kernel
