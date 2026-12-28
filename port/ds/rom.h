// The game's card image, read from its file a piece at a time: what the game asks for at once, the rest by a thread of the console's
// program meanwhile (load_rest). A 256 MB card took 15 seconds to read whole before the game could start. Two DSs with the same game have
// it once in memory (share).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace ds {

class Rom {
public:
    enum : size_t { PIECE = 256 << 10 };
    Rom() = default;
    Rom(const Rom &) = delete;
    Rom &operator=(const Rom &) = delete;
    ~Rom() { close(); }
    bool open(const char *path) {
        close();
        FILE *f = fopen(path, "rb");
        if (!f) return false;
        setvbuf(f, nullptr, _IONBF, 0);  // (the C library copies through a small buffer otherwise)
        c_ = new Card;
        c_->f = f;
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        c_->size = n > 0 ? (size_t)n : 0;
        c_->pieces = std::vector<std::atomic<uint8_t *>>((c_->size + PIECE - 1) / PIECE);
        for (auto &p : c_->pieces) p = nullptr;
        return true;
    }
    // the card another DS has open: as long as that one is
    void share(Rom &other) {
        close();
        c_ = other.c_, lent_ = true;
        if (c_) c_->readers++;
    }
    void close() {
        Card *c = c_;
        c_ = nullptr;
        if (!c) return;
        if (lent_) {
            c->readers--, lent_ = false;
            return;
        }
        for (auto &p : c->pieces) free(p.load());
        fclose(c->f);
        delete c;
    }
    size_t size() const { return c_ ? c_->size : 0; }
    uint8_t operator[](size_t i) const {
        if (i >= size()) return 0xff;
        uint8_t v;
        if (c_->readers > 1) return read(i, &v, 1), v;
        const uint8_t *p = piece(i / PIECE);
        return p ? p[i % PIECE] : 0xff;
    }
    // n bytes from `at`; 0xff past the end
    void read(size_t at, uint8_t *to, size_t n) const {
        std::unique_lock<std::mutex> alone;  // (two that read, and pieces that make room for others: one at a time)
        if (c_ && c_->readers > 1 && !fits()) alone = std::unique_lock<std::mutex>(c_->reading);
        while (n) {
            if (at >= size()) return (void)memset(to, 0xff, n);
            size_t k = PIECE - at % PIECE;
            if (k > n) k = n;
            if (k > c_->size - at) k = c_->size - at;
            const uint8_t *p = piece(at / PIECE);
            if (p) memcpy(to, p + at % PIECE, k);
            else memset(to, 0xff, k);
            at += k, to += k, n -= k;
        }
    }
    // how much of it may stay in memory (all, unless said): past that, pieces make room for others
    void limit(size_t bytes) { if (c_) c_->most = bytes / PIECE < 8 ? 8 : bytes / PIECE; }
    bool fits() const { return !c_ || c_->pieces.size() <= c_->most; }
    // these bytes in place of the file's, inside one piece; before anything else reads it
    void patch(size_t at, const uint8_t *b, size_t n) {
        c_->patch.assign(b, b + n), c_->patch_at = at;
        if (uint8_t *p = c_->pieces[at / PIECE].load()) memcpy(p + at % PIECE, b, n);
    }
    void load_rest(const std::atomic<bool> &stop) {  // (on its own thread; only when it all fits)
        for (size_t i = 0; fits() && c_ && i < c_->pieces.size() && !stop; i++) piece(i);
    }

private:
    struct Card {
        FILE *f = nullptr;
        size_t size = 0, most = ~(size_t)0, kept = 0, next_out = 0;
        std::vector<std::atomic<uint8_t *>> pieces;
        std::vector<uint8_t> patch;
        size_t patch_at = 0;
        std::mutex m, reading;
        std::atomic<int> readers{1};
    };
    const uint8_t *piece(size_t i) const {
        Card &c = *c_;
        if (i >= c.pieces.size()) return nullptr;
        if (const uint8_t *p = c.pieces[i].load(std::memory_order_acquire)) return p;
        std::lock_guard<std::mutex> lock(c.m);
        if (const uint8_t *p = c.pieces[i].load(std::memory_order_acquire)) return p;
        uint8_t *b = nullptr;
        if (c.kept < c.most) b = (uint8_t *)malloc(PIECE);
        if (b) c.kept++;
        for (size_t tried = 0; !b && tried < c.pieces.size(); tried++) {  // (only the game reads then: nobody else holds the piece)
            c.next_out = (c.next_out + 1) % c.pieces.size();
            b = c.pieces[c.next_out].exchange(nullptr);
        }
        if (!b) return nullptr;
        const size_t at = i * PIECE, want = c.size - at < PIECE ? c.size - at : (size_t)PIECE;
        size_t got = 0;
        for (int again = 0; again < 3 && got < want; again++) {
            if (fseek(c.f, (long)(at + got), SEEK_SET)) continue;
            got += fread(b + got, 1, want - got, c.f);
        }
        if (got < want) memset(b + got, 0xff, want - got), fprintf(stderr, "[card] %zu bytes at %zx couldn't be read\n", want - got, at + got);
        if (!c.patch.empty() && c.patch_at / PIECE == i) memcpy(b + c.patch_at % PIECE, c.patch.data(), c.patch.size());
        c.pieces[i].store(b, std::memory_order_release);
        return b;
    }
    Card *c_ = nullptr;
    bool lent_ = false;  // (another DS's card)
};

}  // namespace ds
