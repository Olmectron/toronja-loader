// The game's card image, read from its file a piece at a time: what the game asks for at once, the rest by a thread of the console's
// program meanwhile (load_rest). A 256 MB card took 15 seconds to read whole before the game could start.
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
    ~Rom() { close(); }
    bool open(const char *path) {
        close();
        f_ = fopen(path, "rb");
        if (!f_) return false;
        setvbuf(f_, nullptr, _IONBF, 0);  // (the C library copies through a small buffer otherwise)
        fseek(f_, 0, SEEK_END);
        const long n = ftell(f_);
        size_ = n > 0 ? (size_t)n : 0;
        pieces_ = std::vector<std::atomic<uint8_t *>>((size_ + PIECE - 1) / PIECE);
        for (auto &p : pieces_) p = nullptr;
        return true;
    }
    void close() {
        for (auto &p : pieces_) free(p.load());
        pieces_.clear();
        if (f_) fclose(f_);
        f_ = nullptr, size_ = 0, kept_ = 0, next_out_ = 0;
    }
    size_t size() const { return size_; }
    uint8_t operator[](size_t i) const {
        const uint8_t *p = piece(i / PIECE);
        return p ? p[i % PIECE] : 0xff;
    }
    // n bytes from `at`; 0xff past the end
    void read(size_t at, uint8_t *to, size_t n) const {
        while (n) {
            if (at >= size_) return (void)memset(to, 0xff, n);
            size_t k = PIECE - at % PIECE;
            if (k > n) k = n;
            if (k > size_ - at) k = size_ - at;
            const uint8_t *p = piece(at / PIECE);
            if (p) memcpy(to, p + at % PIECE, k);
            else memset(to, 0xff, k);
            at += k, to += k, n -= k;
        }
    }
    // how much of it may stay in memory (all, unless said): past that, pieces make room for others
    void limit(size_t bytes) { most_ = bytes / PIECE < 8 ? 8 : bytes / PIECE; }
    bool fits() const { return pieces_.size() <= most_; }
    void load_rest(const std::atomic<bool> &stop) {  // (on its own thread; only when it all fits)
        for (size_t i = 0; fits() && i < pieces_.size() && !stop; i++) piece(i);
    }

private:
    const uint8_t *piece(size_t i) const {
        if (i >= pieces_.size()) return nullptr;
        if (const uint8_t *p = pieces_[i].load(std::memory_order_acquire)) return p;
        std::lock_guard<std::mutex> lock(m_);
        if (const uint8_t *p = pieces_[i].load(std::memory_order_acquire)) return p;
        uint8_t *b = nullptr;
        if (kept_ < most_) b = (uint8_t *)malloc(PIECE);
        if (b) kept_++;
        for (size_t tried = 0; !b && tried < pieces_.size(); tried++) {  // (only the game reads then: nobody else holds the piece)
            next_out_ = (next_out_ + 1) % pieces_.size();
            b = pieces_[next_out_].exchange(nullptr);
        }
        if (!b) return nullptr;
        const size_t at = i * PIECE, want = size_ - at < PIECE ? size_ - at : (size_t)PIECE;
        size_t got = 0;
        for (int again = 0; again < 3 && got < want; again++) {
            if (fseek(f_, (long)(at + got), SEEK_SET)) continue;
            got += fread(b + got, 1, want - got, f_);
        }
        if (got < want) memset(b + got, 0xff, want - got), fprintf(stderr, "[card] %zu bytes at %zx couldn't be read\n", want - got, at + got);
        pieces_[i].store(b, std::memory_order_release);
        return b;
    }
    FILE *f_ = nullptr;
    size_t size_ = 0, most_ = ~(size_t)0;
    mutable size_t kept_ = 0, next_out_ = 0;
    mutable std::vector<std::atomic<uint8_t *>> pieces_;
    mutable std::mutex m_;
};

}  // namespace ds
