#include <charconv>

#include "zero/client/keys.hpp"

namespace zero::keys {

namespace {

/// The key a control byte is ctrl with: 0x02 is b, 0x1D is ] (0 is space).
char32_t ctrl_key(unsigned char b) { return b == 0 ? U' ' : static_cast<char32_t>(b < 0x1b ? b + 0x60 : b + 0x40); }

/// Decode one UTF-8 codepoint; returns its length (0 = incomplete). Bytes
/// that aren't well-formed UTF-8 (a stray continuation, an overlong form, a
/// surrogate) come back one at a time, as themselves: never a character
/// that swallows the escape after it.
std::size_t utf8(std::string_view s, char32_t& cp) {
    const auto b = static_cast<unsigned char>(s[0]);
    const std::size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
    if (n == 1) {
        cp = b;
        return 1;
    }
    char32_t v = b & (0x7f >> n);
    for (std::size_t i = 1; i < n && i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if ((c & 0xC0) != 0x80) { cp = b; return 1; }  // (not a continuation: this isn't a character)
        v = (v << 6) | (c & 0x3f);
    }
    if (s.size() < n) return 0;
    constexpr char32_t least[] = {0, 0, 0x80, 0x800, 0x10000};
    if (v < least[n] || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) { cp = b; return 1; }  // overlong, out of range, surrogate
    cp = v;
    return n;
}

void mods(Key& k, int m) {
    m = m > 0 ? m - 1 : 0;
    k.shift = m & 1;
    k.alt = m & 2;
    k.ctrl = m & 4;
}

std::vector<int> params(std::string_view p) {
    // "98:66;5:1" → {98, 5}: kitty sub-parameters (shifted key, event type)
    // ride after ':' and are dropped.
    std::vector<int> out;
    int v = 0;
    bool any = false, sub = false;
    for (char ch : p) {
        if (ch == ';') {
            out.push_back(any ? v : 1);
            v = 0;
            any = sub = false;
        } else if (ch == ':') {
            sub = true;
        } else if (!sub && ch >= '0' && ch <= '9') {
            if (v <= 1'000'000) v = v * 10 + (ch - '0');  // (saturates, far past any key: a long run of digits is not an overflow)
            any = true;
        }
    }
    out.push_back(any ? v : 1);
    return out;
}

/// kitty CSI u, "code:shifted:base ; mods:event ; text": the shifted key
/// (0: not sent).
char32_t shifted_of(std::string_view body) {
    const auto f0 = body.substr(0, body.find(';'));
    const auto c1 = f0.find(':');
    if (c1 == f0.npos) return 0;
    const auto s = f0.substr(c1 + 1, f0.find(':', c1 + 1) - c1 - 1);
    unsigned v = 0;
    if (s.empty() || std::from_chars(s.data(), s.data() + s.size(), v).ec != std::errc{}) return 0;
    return typable(v) ? static_cast<char32_t>(v) : 0;
}

/// ...and the text the key typed, its first codepoint (0: not sent).
char32_t text_of(std::string_view body) {
    const auto a = body.find(';');
    if (a == body.npos) return 0;
    const auto b = body.find(';', a + 1);
    if (b == body.npos) return 0;
    const auto s = body.substr(b + 1, body.find(':', b + 1) - b - 1);
    unsigned v = 0;
    if (s.empty() || std::from_chars(s.data(), s.data() + s.size(), v).ec != std::errc{}) return 0;
    return v >= 0x20 && typable(v) ? static_cast<char32_t>(v) : 0;
}

/// CSI sequence → key. `body` is between ESC [ and the final byte.
std::optional<Key> csi_key(std::string_view body, char final) {
    Key k;
    const auto ps = params(body);
    if (ps.size() > 1) mods(k, ps[1]);
    switch (final) {
        case 'A': k.special = Special::up; return k;
        case 'B': k.special = Special::down; return k;
        case 'C': k.special = Special::right; return k;
        case 'D': k.special = Special::left; return k;
        case 'H': k.special = Special::home; return k;
        case 'F': k.special = Special::end; return k;
        case 'Z': k.special = Special::backtab; return k;
        case '~':
            switch (ps[0]) {
                case 1: case 7: k.special = Special::home; return k;
                case 4: case 8: k.special = Special::end; return k;
                case 3: k.special = Special::del; return k;
                case 5: k.special = Special::page_up; return k;
                case 6: k.special = Special::page_down; return k;
                case 27:  // xterm modifyOtherKeys: ESC [ 27 ; <mods> ; <code> ~
                    if (ps.size() < 3) return std::nullopt;
                    switch (ps[2]) {
                        case 13: k.special = Special::enter; return k;
                        case 9: k.special = Special::tab; return k;
                        case 27: k.special = Special::escape; return k;
                        case 127: k.special = Special::backspace; return k;
                        default:
                            if (!typable(static_cast<unsigned long>(ps[2]))) return std::nullopt;
                            k.cp = static_cast<char32_t>(ps[2]);
                            return k;
                    }
                default: return std::nullopt;
            }
        case 'u': {
            const int code = ps[0];
            // kitty "report all keys": Shift, Ctrl, Caps Lock... alone are not keys
            if ((code >= 57358 && code <= 57360) || (code >= 57441 && code <= 57454)) return std::nullopt;
            switch (code) {
                case 13: k.special = Special::enter; return k;
                case 9: k.special = Special::tab; return k;
                case 27: k.special = Special::escape; return k;
                case 127: k.special = Special::backspace; return k;
                default:
                    if (!typable(static_cast<unsigned long>(code))) return std::nullopt;
                    k.cp = static_cast<char32_t>(code);
                    break;
            }
            // The code is the key's own, unshifted ("/" for ?, "\" for |):
            // what it typed is the text it carries (flag 16: a third field),
            // else its shifted key (flag 4: "47:63"). ⌃B ? is help, not find.
            if (const auto t = text_of(body); t > 0) {
                k.cp = t;
                k.shift = false;  // (it's in the character now)
            } else if (const auto s = shifted_of(body); s > 0 && k.shift) {
                k.cp = s;
                k.shift = false;
            }
            return k;
        }
        default: return std::nullopt;
    }
}

}  // namespace

namespace {
/// kitty progressive enhancement (flag 2) reports key releases as
/// "<code>;<mods>:3u". A release is not a key press.
bool is_release(std::string_view body) {
    const auto semi = body.find(';');
    if (semi == body.npos) return false;
    const auto mods = body.substr(semi + 1, body.find(';', semi + 1) - semi - 1);
    return mods.ends_with(":3");
}
}  // namespace

std::vector<Key> decode(std::string_view in, std::string& rest, bool final_flush) {
    std::vector<Key> out;
    std::size_t i = 0;
    while (i < in.size()) {
        const auto b = static_cast<unsigned char>(in[i]);
        if (b == 0x1b) {
            if (i + 1 >= in.size()) {
                if (!final_flush) break;
                out.push_back({.special = Special::escape});
                ++i;
                continue;
            }
            const char k = in[i + 1];
            if (k == '\x1b') {  // ESC ESC: the first is the Escape key
                out.push_back({.special = Special::escape});
                ++i;
                continue;
            }
            if (k == '[' || k == 'O') {
                // parameters and intermediates (0x20-0x3f), then a final byte (0x40-0x7e).
                // Anything else ends it unfinished -- a control (an Enter, the next ESC) is a
                // key of its own, not part of this -- and a long run of parameters is no key.
                std::size_t j = i + 2;
                while (j < in.size() && static_cast<unsigned char>(in[j]) >= 0x20 && static_cast<unsigned char>(in[j]) <= 0x3f) ++j;
                if (j >= in.size()) {
                    if (!final_flush && j - i <= 64) break;  // (more may come)
                    i = in.size();
                    continue;
                }
                if (static_cast<unsigned char>(in[j]) < 0x40 || static_cast<unsigned char>(in[j]) > 0x7e || j - i > 64) {
                    i = j;  // (what stopped it is read as itself)
                    continue;
                }
                const auto body = in.substr(i + 2, j - i - 2);
                if (!is_release(body))
                    if (auto key = csi_key(body, in[j])) out.push_back(*key);
                i = j + 1;
                continue;
            }
            // ESC + char = Alt+char
            char32_t cp = 0;
            const std::size_t n = utf8(in.substr(i + 1), cp);
            if (n == 0) break;
            Key key{.cp = cp, .alt = true};
            if (cp == 0x7f) key = {.special = Special::backspace, .alt = true};
            else if (cp > 0 && cp < 0x20 && cp != '\r' && cp != '\t') key = {.cp = ctrl_key(static_cast<unsigned char>(cp)), .ctrl = true, .alt = true};  // ESC ⌃B: Alt+⌃B
            out.push_back(key);
            i += 1 + n;
            continue;
        }
        if (b == '\r' || b == '\n') { out.push_back({.special = Special::enter}); ++i; continue; }
        if (b == '\t') { out.push_back({.special = Special::tab}); ++i; continue; }
        if (b == 0x7f || b == 0x08) { out.push_back({.special = Special::backspace}); ++i; continue; }
        if (b < 0x20) {
            out.push_back({.cp = ctrl_key(static_cast<unsigned char>(b)), .ctrl = true});
            ++i;
            continue;
        }
        char32_t cp = 0;
        const std::size_t n = utf8(in.substr(i), cp);
        if (n == 0) break;
        out.push_back({.cp = cp});
        i += n;
    }
    rest.assign(in.substr(i));
    return out;
}

std::size_t match_prefix(std::string_view in, char letter) {
    if (in.empty()) return 0;
    if (static_cast<unsigned char>(in[0]) == static_cast<unsigned char>(letter & 0x1f)) return 1;
    if (in.size() < 6 || in[0] != '\x1b' || in[1] != '[') return 0;
    std::size_t end = 2;
    while (end < in.size() && end < 32 && !(in[end] >= 0x40 && in[end] <= 0x7e)) ++end;
    if (end >= in.size() || end >= 32) return 0;
    const auto body = in.substr(2, end - 2);
    if (is_release(body)) return 0;  // the program asked for releases: it gets them
    const auto ps = params(body);
    const auto ctrl_only = [](int m) { return ((m - 1) & 4) && !((m - 1) & ~(4 | 64 | 128)); };  // ignoring caps/num lock
    const int code = static_cast<unsigned char>(letter);
    // kitty: ESC [ <code>[:alt] ; <mods>[:event] u
    if (in[end] == 'u' && ps.size() >= 2 && ps[0] == code && ctrl_only(ps[1])) return end + 1;
    // xterm modifyOtherKeys (vim/neovim turn it on): ESC [ 27 ; <mods> ; <code> ~
    if (in[end] == '~' && ps.size() >= 3 && ps[0] == 27 && ps[2] == code && ctrl_only(ps[1])) return end + 1;
    return 0;
}

}  // namespace zero::keys
