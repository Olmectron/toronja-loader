// A vertex program's GLSL as the deko3d build draws it, the same on the console (gl_backend.cpp's vp_shader) and on the PC
// (tools/switch/vertex_shaders.cpp, which writes the shaders ahead): dkgl.cpp finds a compiled shader by the hash of its text, so both
// must write the same text to the byte.
#pragma once
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "shader_text.h"

#ifndef DK_TEXT_LOG
#define DK_TEXT_LOG(...) ((void)0)
#endif
#ifndef DK_TEXT_UNROLL
#define DK_TEXT_UNROLL 1
#endif

// A vertex program's loops written out, for deko3d: uam's code for a loop drew wrong (game K's 2D program, its only one of 66 with a
// loop: letters and quads missing at random; whole with the CPU shading it, at 25 fps for 60: console, 2026-11-23). Each
//     for (int itN = 0; itN <= uInt[K].x; itN++) { body }
// becomes UNROLL copies of the body, each under "if (itN <= uInt[K].x)", the innermost loop first. A draw whose register K counts
// further than that gets a second form of the program, with UNROLL_MORE (gl_draw); past those too, the CPU shades it. False: a loop this
// doesn't know how to write out.
inline constexpr int UNROLL = 4, UNROLL_MORE = 16;
inline bool unroll_loops(std::string &s, std::vector<uint8_t> &ints, int rounds = UNROLL) {
    for (;;) {
        const size_t at = s.rfind("for (int it");
        if (at == std::string::npos) return true;
        const size_t open = s.find('{', at), reg = s.find("uInt[", at), name_end = s.find(' ', at + 9);
        if (open == std::string::npos || reg == std::string::npos || reg > open || name_end == std::string::npos || name_end > open) return false;
        const std::string name = s.substr(at + 9, name_end - (at + 9));  // "itN"
        const int k = s[reg + 5] - '0';
        if (k < 0 || k > 3 || s[reg + 6] != ']') return false;
        size_t close = open + 1;
        for (int depth = 1; close < s.size(); close++) {
            if (s[close] == '{') depth++;
            else if (s[close] == '}' && --depth == 0) break;
        }
        if (close >= s.size()) return false;
        const std::string body = s.substr(open + 1, close - open - 1);
        if (body.find("break") != std::string::npos || body.find("continue") != std::string::npos) return false;
        std::string out = "{ int " + name + " = 0;\n";
        for (int i = 0; i < rounds; i++) out += "if (" + name + " <= uInt[" + std::to_string(k) + "].x) {" + body + "}\n" + name + "++;\n";
        out += "}";
        s.replace(at, close + 1 - at, out);
        ints.push_back((uint8_t)k);
    }
}
// main()'s "if (cond) { ... } [else { ... }]" as plain code: each assignment in them "x = p ? (y) : x", with p the condition kept
// before them, the innermost first. For the program with a loop (game K's 2D: a sprite's data for each vertex from the uniforms,
// chosen by its v0): uam's code for it drew wrong with the loop as a loop and written out alike, letters missing and quads as
// squares at random, and whole with the CPU shading it (dkgl.txt test 4, console, 2026-12-04); OpenGL's Mesa draws the same text
// right. Its tests depend on each vertex: this leaves uam no branches to get wrong. False: something this doesn't know how to write.
inline int dk_flatten_ifs = 1;  // (dkgl.txt: flatten_ifs)
// "p ? (rhs) : lhs" as GLSL that has no branch: mix with a bool (a select; Mesa's GLSL makes "?:" an if and else, and uam's code for
// those was what drew wrong: game K's billboard particles kept a texture coordinate at 0 the CPU had at +-0.5, dkgl.txt test's
// [dk out], console, 2026-12-04). c0 and c1 are bools, a0, a1, aL and the unrolled loops' itN ints; the rest floats, by the swizzle.
// (dkgl.txt sel_form) how the tests are written for uam, bits: 1 floats chosen by arithmetic (mix with a float 0 or 1: no select
// instruction), 2 an input negated by its sign bit (vs_negi), 4 the ifs left as they are, 8 vs_rel's branch kept, 16 the quaternion's. The test's [dk out] tries each.
inline int dk_sel_form = 0;
inline std::string select_text(const std::string &lhs, const std::string &rhs, const std::string &p) {
    const std::string name = lhs.substr(0, lhs.find_first_of(".["));
    if (name == "c0" || name == "c1") return "(" + p + " && (" + rhs + ")) || (!" + p + " && " + lhs + ")";
    if (name == "a0" || name == "a1" || name == "aL" || name.compare(0, 2, "it") == 0)
        return "int(mix(float(" + lhs + "), float(" + rhs + "), " + p + "))";
    const size_t dot = lhs.find('.');
    const size_t n = dot == std::string::npos ? 4 : lhs.size() - dot - 1;
    if (dk_sel_form & 1) return "mix(" + lhs + ", " + rhs + ", " + (n == 1 ? "float(" + p + ")" : "vec" + std::to_string(n) + "(float(" + p + "))") + ")";
    return "mix(" + lhs + ", " + rhs + ", " + (n == 1 ? p : "bvec" + std::to_string(n) + "(" + p + ")") + ")";
}
inline std::string pred_statements(const std::string &body, const std::string &p, bool &ok) {
    std::string out;
    size_t i = 0;
    while (i < body.size()) {
        const char c = body[i];
        if (c == '{' || c == '}' || c == ' ' || c == '\n' || c == '\t' || c == '\r') {
            out += c, i++;
            continue;
        }
        size_t e = i;  // the statement's ';' (outside brackets)
        for (int depth = 0; e < body.size(); e++) {
            if (body[e] == '(' || body[e] == '[') depth++;
            else if (body[e] == ')' || body[e] == ']') depth--;
            else if (body[e] == ';' && depth == 0) break;
            else if ((body[e] == '{' || body[e] == '}') && depth == 0) break;
        }
        if (e >= body.size() || body[e] != ';') {
            ok = false;
            return body;
        }
        const std::string st = body.substr(i, e - i);
        i = e + 1;
        static const char *k_types[] = {"vec4 ", "vec3 ", "vec2 ", "float ", "int ", "bool ", "ivec4 "};
        bool decl = false;
        for (const char *t : k_types) decl |= st.compare(0, strlen(t), t) == 0;
        if (decl) {
            out += st + ";";
            continue;
        }
        size_t op = std::string::npos;  // the assignment's '=' (outside brackets)
        for (size_t k = 0, depth = 0; k < st.size(); k++) {
            const char ch = st[k];
            if (ch == '(' || ch == '[') depth++;
            else if (ch == ')' || ch == ']') depth--;
            else if (ch == '=' && depth == 0 && (k + 1 >= st.size() || st[k + 1] != '=') &&
                     (k == 0 || !strchr("=!<>", st[k - 1]))) {
                op = k;
                break;
            }
        }
        if (op == std::string::npos || op == 0) {
            ok = false;
            return body;
        }
        const bool compound = strchr("+-*/", st[op - 1]) != nullptr;
        std::string lhs = st.substr(0, compound ? op - 1 : op), rhs = st.substr(op + 1);
        while (!lhs.empty() && lhs.back() == ' ') lhs.pop_back();
        if (compound) rhs = lhs + " " + st[op - 1] + " (" + rhs + ")";
        out += lhs + " = " + select_text(lhs, rhs, p) + ";";
    }
    return out;
}
inline bool flatten_ifs(std::string &s) {
    const size_t main_at = s.find("void main()");
    if (main_at == std::string::npos) return false;
    for (int n = 0;; n++) {
        const size_t at = s.rfind("if (");
        if (at == std::string::npos || at < main_at) return true;
        size_t close_paren = at + 3;
        for (int depth = 0; close_paren < s.size(); close_paren++) {
            if (s[close_paren] == '(') depth++;
            else if (s[close_paren] == ')' && --depth == 0) break;
        }
        if (close_paren + 2 >= s.size() || s.compare(close_paren + 1, 2, " {") != 0) return false;
        const std::string cond = s.substr(at + 3, close_paren - (at + 3) + 1);
        auto block_end = [&](size_t open) {  // the '}' that closes the '{' at open
            size_t k = open + 1;
            for (int depth = 1; k < s.size(); k++) {
                if (s[k] == '{') depth++;
                else if (s[k] == '}' && --depth == 0) return k;
            }
            return std::string::npos;
        };
        const size_t open = close_paren + 2, close = block_end(open);
        if (close == std::string::npos) return false;
        size_t end = close + 1;
        std::string else_body;
        if (s.compare(close + 1, 7, " else {") == 0) {
            const size_t eopen = close + 7, eclose = block_end(eopen);
            if (eclose == std::string::npos) return false;
            else_body = s.substr(eopen + 1, eclose - eopen - 1);
            end = eclose + 1;
        }
        bool ok = true;
        const std::string p = "fl" + std::to_string(n);
        std::string out = "{ bool " + p + " = " + cond + ";" + pred_statements(s.substr(open + 1, close - open - 1), p, ok);
        if (!else_body.empty()) out += pred_statements(else_body, "!" + p, ok);
        out += "}";
        if (!ok) return false;
        s.replace(at, end - at, out);
    }
}
// The position computed as written: no multiply and add made one fused instruction. uam (and Mesa) fuse "a * b + c" only where the
// product has one reader in the same block, so two vertex programs that compute a position with the same PICA instructions could round
// it differently, and what a game draws twice over the same triangles with two programs (a ground and the light over it) fought for
// the depth test: whole triangles of the second flickered in one game, and didn't with the vertex programs on the CPU (console, 2026-12-05;
// checked on the PC: the compiled shader differs with it). "precise" on the position reaches everything it is computed from.
// (Its depth is not held in range here: for a day it was, a vertex at a time, and a plane a game draws past the far end, which GL
// clips away, came out bent through the ground it lies under, in stripes: console, 2026-12-05. The PICA clamps each pixel.)
// A game can turn it off (dk_precise = 0: precise_position = 0 in its folder's render.txt, read by the console and by the build): one
// that draws both screens into one target, the bottom first, showed the bottom screen's picture through the top one's, and its 3D
// objects in parts, with it on, and didn't before it (console, 2026-12-05): the top screen's depth clear, a plane at the far end,
// computed unfused, came out just past it and was clipped away.
// 2: the same without the word "precise" (the test of 2026-12-06): uam's code for a "precise" program lost a vertex's y in two programs
// of one game (the ground under its backdrop missing; checked with the in-game "Compare vertex shaders": every program right without
// it), and without it the same game's ground and the light over it fought again. Here each product goes through an XOR with a
// uniform's 0 (uDraw.z: 0 in every draw), which no compiler sees through, so none is fused into an add, which is what "precise" was for.
inline int dk_precise = 1;
inline const char *const k_position_line = "gl_Position = vec4(p.x, p.y, 2.0 * (p.z * uDraw.x + uDraw.y * p.w) - p.w, p.w);";
inline void dk_precise_position(std::string &glsl) {
    static const char *k_p = "    vec4 p = vec4(";
    if (const size_t at = glsl.find(k_p); dk_precise == 1 && at != std::string::npos) glsl.insert(at + 4, "precise ");
    static const char *k_mul = "vec4 vs_mul(vec4 a, vec4 b) { return a * b; }";
    if (const size_t at = glsl.find(k_mul); dk_precise == 2 && at != std::string::npos)
        glsl.replace(at, strlen(k_mul), "vec4 vs_mul(vec4 a, vec4 b) { return uintBitsToFloat(floatBitsToUint(a * b) ^ floatBitsToUint(uDraw.zzzz)); }");
    // (a text the card kept from the build of 2026-12-05 that held the depth in range: its line as now)
    static const std::string k_old = "float zc_ = 2.0 * (p.z * uDraw.x + uDraw.y * p.w) - p.w; zc_ = mix(zc_, clamp(zc_, -p.w, p.w), p.z <= 0.0 && p.z >= -p.w); "
                                     "gl_Position = vec4(p.x, p.y, zc_, p.w);";
    if (const size_t at = glsl.find(k_old); at != std::string::npos) glsl.replace(at, k_old.size(), k_position_line);
}
// a vertex program's GLSL as uam gets it: its tests as selects (flatten_ifs) and the helpers' branches too, in the form dk_sel_form
inline std::string dk_shape(std::string glsl, int form, uint32_t entry, uint64_t key) {
    const int was = dk_sel_form;
    dk_sel_form = form;
    dk_precise_position(glsl);
    if (dk_flatten_ifs && !(form & 4)) {
        std::string flat = glsl;
        if (flatten_ifs(flat)) glsl = std::move(flat);
        else if (key) DK_TEXT_LOG("[gl] vertex program entry %u (%016llx): its tests not written as selects (a form this doesn't know)\n", entry,
                          (unsigned long long)key);
        static const char *k_rel = "vec4 vs_rel(int base, int off) { if (off < -128 || off > 127) off = 0; int u = (base + off) & 127; return u >= 96 ? vec4(1.0) : f[u]; }";
        static const char *k_quat = "q = d > 0.0 ? q * (1.0 / d) : vec4(0.0, 0.0, 0.0, 1.0);";
        if (size_t at = glsl.find(k_rel); at != std::string::npos && !(form & 8))
            glsl.replace(at, strlen(k_rel), "vec4 vs_rel(int base, int off) { bool far = (off < -128) || (off > 127); int u = (base + int(mix(float(off), 0.0, far))) & 127; "
                                            "return mix(f[min(u, 95)], vec4(1.0), bvec4(u >= 96)); }");
        if (size_t at = glsl.find(k_quat); at != std::string::npos && !(form & 16))
            glsl.replace(at, strlen(k_quat), "q = mix(vec4(0.0, 0.0, 0.0, 1.0), q * (1.0 / max(d, 1e-30)), bvec4(d > 0.0));");
    }
    if (form & 2) {  // "-(vN)" by its sign bit: no negation for uam to fold into what reads it
        bool any = false;
        for (size_t at = glsl.find("-(v"); at != std::string::npos; at = glsl.find("-(v", at + 1)) {
            size_t e = at + 3;
            while (e < glsl.size() && isdigit((unsigned char)glsl[e])) e++;
            if (e == at + 3 || e >= glsl.size() || glsl[e] != ')') continue;
            glsl.replace(at, 2, "vs_negi(");
            any = true;
        }
        const size_t m = glsl.find("void main()");
        if (any && m != std::string::npos)
            glsl.insert(m, "vec4 vs_negi(vec4 x) { return uintBitsToFloat(floatBitsToUint(x) ^ uvec4(0x80000000u)); }\n");
    }
    dk_sel_form = was;
    return glsl;
}
// a vertex program's GLSL (gen_vs_glsl's, for_gl'd, its position line GL's) as deko3d draws it: loops written out, tests as selects;
// empty: the CPU shades it. The same for a draw (vp_shader) and for a text on the card at the start (gl_start)
// its "layout(location = N) in vec4 vN;" lines for inputs main() never reads, out: the console's gen_vs_glsl declared some the PC's
// didn't for the same program (game K: v4 to v6 in 24 of 43, 2026-12-04), and a text that differs by a byte is another shader's name
inline void dk_unused_inputs_out(std::string &glsl) {
    auto token_at = [&](const std::string &name, size_t from, size_t skip_a, size_t skip_b) {
        for (size_t at = glsl.find(name, from); at != std::string::npos; at = glsl.find(name, at + 1)) {
            if (at >= skip_a && at < skip_b) continue;
            const char before = at ? glsl[at - 1] : ' ', after = at + name.size() < glsl.size() ? glsl[at + name.size()] : ' ';
            if (!isalnum((unsigned char)before) && before != '_' && !isalnum((unsigned char)after) && after != '_') return true;
        }
        return false;
    };
    for (size_t at = glsl.find("layout(location = "); at != std::string::npos;) {
        const size_t end = glsl.find('\n', at);
        if (end == std::string::npos) break;
        const std::string line = glsl.substr(at, end - at);
        const size_t v = line.find(") in vec4 ");
        if (v == std::string::npos || line.back() != ';') {
            at = glsl.find("layout(location = ", end);
            continue;
        }
        const std::string name = line.substr(v + 10, line.size() - 1 - (v + 10));
        if (!token_at(name, 0, at, end + 1)) {
            glsl.erase(at, end + 1 - at);
            at = glsl.find("layout(location = ", at);
        } else {
            at = glsl.find("layout(location = ", end);
        }
    }
}
inline std::string dk_vertex_glsl(std::string glsl, std::vector<uint8_t> &loop_ints, std::string *raw, uint32_t entry, uint64_t key, int rounds = UNROLL) {
    dk_unused_inputs_out(glsl);
    if (glsl.find("for (int it") != std::string::npos) {
        // (unroll_loops = 0 in sdmc:/3ds-nx/dkgl.txt leaves them to the CPU. The fatal error screen of the first start with a loop
        // written out was the shader pack's leak of open files, dkgl.cpp's pack_add, not this)
        if (!DK_TEXT_UNROLL) {
            DK_TEXT_LOG("[gl] vertex program entry %u (%016llx) has a loop: the CPU shades it (deko3d)\n", entry, (unsigned long long)key);
            return std::string();
        }
        if (!unroll_loops(glsl, loop_ints, rounds)) {
            DK_TEXT_LOG("[gl] vertex program entry %u (%016llx) has a loop that isn't written out: the CPU shades it (deko3d)\n", entry,
                (unsigned long long)key);
            loop_ints.clear();
            return std::string();
        }
        DK_TEXT_LOG("[gl] vertex program entry %u (%016llx): %zu loops written out, %d rounds each (deko3d)\n", entry, (unsigned long long)key,
            loop_ints.size(), rounds);
    }
    // (every vertex program, not only the one with a loop: game K's particles, with tests on each vertex's data and no loop, came out
    // as squares and its battery white, and right with the CPU shading them, console, 2026-12-04)
    if (raw) *raw = glsl;
    // vs_rel by its index: uam's code for the select form was wrong where a0 comes from the uniforms (game K's models: positions
    // off), and for the branch where it comes from each vertex (its particles: a texture coordinate at the quad's centre, its battery
    // white); each right in the other case (dkgl.txt test's [dk form], 19 programs at 4 of their draws each, console, 2026-12-04)
    bool rel_uniform = true;
    for (size_t at = glsl.find("vec4 a_ = "); at != std::string::npos; at = glsl.find("vec4 a_ = ", at + 1)) {
        const size_t semi = glsl.find(';', at);
        if (semi == std::string::npos || glsl.compare(semi + 2, 1, "a") != 0) continue;
        const std::string from = glsl.substr(at + 10, semi - at - 10);
        if (from.compare(0, 2, "f[") != 0 && from.compare(0, 3, "(f[") != 0) rel_uniform = false;
    }
    return dk_shape(glsl, dk_sel_form | (rel_uniform ? 8 : 0), entry, key);
}

// the text a draw hands GL for gen_vs_glsl's: for_gl'd (deko3d's GL is 4.6), its position line GL's, dk_vertex_glsl's, separable.
// Empty: the CPU shades it (a loop not written out, or a position line shadergen.cpp no longer writes).
// (gl_text: the text before dk_vertex_glsl, as the console keeps it on the card, vs_<key>.glsl)
inline std::string dk_vertex_text(std::string glsl, std::vector<uint8_t> &loop_ints, std::string *gl_text = nullptr, uint32_t entry = 0, uint64_t key = 0) {
    glsl = shader_text::for_gl(std::move(glsl), false, true);
    const std::string from = "gl_Position = vec4(p.x, -p.y, p.z * uDraw.x + uDraw.y * p.w, p.w);";
    const size_t p = glsl.find(from);
    if (p == std::string::npos) return std::string();
    glsl.replace(p, from.size(), k_position_line);
    if (gl_text) *gl_text = glsl;
    glsl = dk_vertex_glsl(glsl, loop_ints, nullptr, entry, key);
    return glsl.empty() ? glsl : shader_text::separable_vs(glsl);
}
