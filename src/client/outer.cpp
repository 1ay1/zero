#include "zero/client/outer.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <variant>
#include <vector>

#include <toe/term/update.hpp>

#include "zero/term/snapshot.hpp"

namespace zero::client {

namespace {

std::string cup(int row1, int col1) {
    return "\x1b[" + std::to_string(row1) + ";" + std::to_string(col1) + "H";
}

int to_int(std::string_view s, int dflt = 0) {
    int v = dflt;
    if (s.empty()) return v;
    // a parameter too big for an int is still a big number (terminals clamp
    // it to the screen): not the default, or a clamp would let it through
    if (std::from_chars(s.data(), s.data() + s.size(), v).ec == std::errc::result_out_of_range) return 1 << 30;
    return v;
}

std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    for (;;) {
        const auto j = s.find(sep, i);
        out.push_back(s.substr(i, j == s.npos ? s.npos : j - i));
        if (j == s.npos) break;
        i = j + 1;
    }
    return out;
}

/// Length of the escape sequence at s[0] == ESC; 0 if incomplete.
std::size_t seq_len(std::string_view s) {
    if (s.size() < 2) return 0;
    const unsigned char k = static_cast<unsigned char>(s[1]);
    // ESC ESC: the first was abandoned; the second starts the real sequence
    // (a terminal reads it so -- skipping both would let what follows
    // through unexamined)
    if (k == 0x1b) return 1;
    if (k == '[') {
        for (std::size_t i = 2; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c >= 0x40 && c <= 0x7e) return i + 1;
            if (c < 0x20 || c > 0x7e || i >= 512) return i;  // malformed: hand it on as is
        }
        return 0;
    }
    if (k == ']' || k == 'P' || k == '_' || k == '^' || k == 'X') {
        for (std::size_t i = 2; i < s.size(); ++i) {
            if (k == ']' && s[i] == '\a') return i + 1;
            if (s[i] == '\x1b') {
                if (i + 1 >= s.size()) return 0;
                return s[i + 1] == '\\' ? i + 2 : i;
            }
        }
        return s.size() > (16u << 20) ? s.size() : 0;
    }
    if (k >= 0x20 && k <= 0x2f) {
        for (std::size_t i = 2; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c >= 0x30 && c <= 0x7e) return i + 1;
            if (c < 0x20 || i >= 64) return i;  // malformed: hand it on
        }
        return 0;
    }
    return 2;
}

/// Bytes at the end of `s` that start an incomplete UTF-8 sequence.
std::size_t utf8_tail(std::string_view s) {
    const std::size_t n = s.size();
    for (std::size_t back = 1; back <= 3 && back <= n; ++back) {
        const auto b = static_cast<unsigned char>(s[n - back]);
        if ((b & 0xC0) == 0x80) continue;  // continuation
        const std::size_t need = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
        return need > back ? back : 0;
    }
    return 0;
}

struct Csi {
    char marker = 0;
    std::string_view params, inter;
    char final = 0;
};

Csi parse_csi(std::string_view seq) {
    Csi c;
    std::string_view b = seq.substr(2);
    c.final = b.back();
    b.remove_suffix(1);
    if (!b.empty() && b[0] >= 0x3c && b[0] <= 0x3f) {
        c.marker = b[0];
        b.remove_prefix(1);
    }
    std::size_t pe = 0;
    while (pe < b.size() && b[pe] >= 0x30 && b[pe] <= 0x3f) ++pe;
    c.params = b.substr(0, pe);
    c.inter = b.substr(pe);
    return c;
}

/// The SGR parameters out of a DECRPSS reply ("\eP1$r0;1;31m\e\\").
std::string_view dcs_body(std::string_view reply, std::string_view after) {
    const auto at = reply.find(after);
    if (at == reply.npos) return {};
    auto body = reply.substr(at + after.size());
    const auto end = body.find('\x1b');
    return body.substr(0, end);
}

}  // namespace

Outer::Outer() = default;
Outer::~Outer() = default;
Outer::Outer(Outer&&) noexcept = default;
Outer& Outer::operator=(Outer&&) noexcept = default;

const toe::term::Screen& Outer::screen() const { return m_->screen; }

bool Outer::program_wants_mouse() const {
    return m_ && m_->screen.mouse_mode() != toe::term::Screen::MouseMode::off;
}

void Outer::feed(std::string_view bytes) {
    if (m_) (void)toe::term::feed_output(*m_, bytes);  // replies: none expected (queries are filtered upstream)
}

void Outer::claim_foreign(std::string_view bytes) {
    // The rows from before zero stop being the terminal's once the program
    // takes them: `clear` / ctrl-L erase them for real, and a cursor that
    // went up there writes over them. Left counted, the menu's rows over
    // them would never be given back (restore_rows leaves foreign rows be).
    if (!m_ || foreign_ <= 0 || fullscreen_ || m_->screen.on_alt_screen()) return;
    if (bytes.find("\x1b[2J") != bytes.npos || bytes.find("\x1b[3J") != bytes.npos) {
        set_foreign(0);
    } else if (const int row = m_->screen.cursor().row.get(); row < foreign()) {
        set_foreign(row);
    }
}

std::string Outer::query(std::string_view q) const {
    std::string out;
    if (!m_) return out;
    for (auto& c : toe::term::feed_output(*m_, q))
        if (auto* w = std::get_if<toe::WriteChild>(&c)) out += w->bytes;
    return out;
}

std::string Outer::attach(proto::Size full, int cursor_row, bool fullscreen) {
    full_ = full;
    fullscreen_ = fullscreen;
    toe::term::Config cfg;
    cfg.scrollback_lines = 0;          // the mirror needs the screen, not history
    cfg.allow_resize_requests = false;
    m_ = std::make_unique<toe::term::Model>(cfg, toe::Extent{full.cols, full.rows});
    carry_.clear();

    std::string out;
    if (fullscreen) {  // the whole window, on the alternate screen
        const std::string setup = "\x1b[1;" + std::to_string(program_size().rows) + "r\x1b[H";
        out = "\x1b[?1049h\x1b[H\x1b[2J" + setup;
        feed(setup);
        bar_ver_ = ~0ull;
        return out;
    }
    int r = std::clamp(cursor_row, 0, full.rows - 1);
    // The shell left the cursor on the last row: scroll once (no region yet,
    // so it lands in native scrollback) to free that row for the bar.
    if (r >= full.rows - 1) {
        out += "\r\n";
        r = full.rows - 2;
    }
    const std::string setup = "\x1b[1;" + std::to_string(program_size().rows) + "r" + cup(r + 1, 1);
    out += setup;
    feed(setup);
    bar_ver_ = ~0ull;  // draw the bar
    return out;
}

std::string Outer::resize(proto::Size full) {
    full_ = full;
    if (!m_) return attach(full, full.rows - 1);
    toe::term::resize(*m_, toe::Extent{full.cols, full.rows});
    const std::string region = "\x1b[1;" + std::to_string(program_size().rows) + "r";
    feed(region);
    bar_ver_ = ~0ull;
    bar_ = -1;  // the terminal reflowed: its old row means nothing (the repaint covers it)
    return region;  // the server's repaint puts the cursor back
}

void Outer::reset_tab() {
    // The resync that follows repaints the program rows; keep modes the
    // mirror tracked, and the region -- but not the old tab's keyboard: its
    // pushed levels mustn't come back when the new tab's program pops (the
    // repaint says the new one's flags).
    carry_.clear();
    feed("\x1b[<99u\x1b[=0;1u\x1b[>4m");
    bar_ver_ = ~0ull;
}

std::string Outer::set_fullscreen(bool on) {
    if (on == fullscreen_ || !m_) return {};
    fullscreen_ = on;
    const int pr = program_size().rows;
    std::string out;
    if (on) {
        // onto the alternate screen (the terminal keeps what was there), then
        // the program's screen as the mirror has it
        out = "\x1b[?1049h\x1b[H\x1b[2J";
    } else if (!m_->screen.on_alt_screen()) {
        // back to the normal screen and its scrollback; the program's rows
        // are repainted over what was there when fullscreen began
        out = "\x1b[?1049l";
    }
    out += ui_begin() + "\x1b[1;" + std::to_string(pr) + "r" + term::paint_rows(*m_, 0, pr - 1) + ui_end();
    bar_ = -1;
    bar_ver_ = ~0ull;
    return out;
}

std::string Outer::detach() {
    if (fullscreen_) {
        // give the window back as it was before zero took it
        return "\x1b[?2026l\x1b[r\x1b[0m\x1b[?1049l";
    }
    // Drop the region (homes the cursor), then clear the bar's row and leave
    // the cursor on it: the shell's prompt goes right under the program's
    // last line, inline, wherever that is.
    std::string out = "\x1b[?2026l";
    if (covered_) {  // (off zero's cover first: your screen, as it was)
        out += "\x1b[?1049l";
        covered_ = false;
        bar_ = cover_bar_;
    }
    out += "\x1b[r";
    out += cup((bar_ >= 0 ? bar_ : want_bar_row()) + 1, 1);
    out += "\x1b[0m\x1b[2K";
    return out;
}

int Outer::want_bar_row() const {
    const int last = full_.rows - 1;
    if (!m_ || last <= 0) return last;
    const auto& s = m_->screen;
    if (s.on_alt_screen() || pinned_ || fullscreen_) return last;  // full-screen programs (or the setting): the bar goes to the bottom
    int low = s.cursor().row.get();
    for (int r = program_size().rows - 1; r > low; --r) {
        bool content = false;
        for (const auto& c : s.row(toe::Row{r}))
            if (!c.blank()) { content = true; break; }
        if (content) { low = r; break; }
    }
    return std::min(low + 1, last);
}

bool Outer::bar_damaged() const {
    return m_ && (bar_ < 0 || bar_ != want_bar_row() || m_->screen.row_version(bar_) != bar_ver_);
}

std::string Outer::place_bar() {
    const int want = want_bar_row();
    std::string out;
    if (bar_ >= 0 && bar_ != want) out = term::paint_rows(*m_, bar_, bar_);  // what's under the old one
    bar_ = want;
    return out;
}

void Outer::ack_bar() { bar_ver_ = m_ && bar_ >= 0 ? m_->screen.row_version(bar_) : 0; }

namespace {
/// Output that can't leave the cursor's row or scroll: text that ends before
/// the margin, CR, BS, TAB, BEL, and row-local CSIs (SGR, EL, ECH, ICH, DCH,
/// CUB) such as a shell's syntax-highlighted echo. Bytes over-count wide
/// characters, which only errs toward "unsafe".
bool stays_on_row(std::string_view b, int col, int cols) {
    int text = 0;  // columns the cursor may advance (counted generously)
    for (std::size_t i = 0; i < b.size(); ++i) {
        const auto u = static_cast<unsigned char>(b[i]);
        if (u == '\n' || u == '\v' || u == '\f') return false;
        if (u == 0x1b) {
            if (i + 1 >= b.size() || b[i + 1] != '[') return false;
            std::size_t j = i + 2;
            while (j < b.size() && ((b[j] >= '0' && b[j] <= '9') || b[j] == ';' || b[j] == ':')) ++j;
            if (j >= b.size() || !std::string_view("mKX@PD").contains(b[j])) return false;
            i = j;
            continue;
        }
        if (u >= 0x20) ++text;
        else if (u == '\t') text += 8;  // up to the next stop
        else if (u == '\r') {           // back to column 0: what follows counts from there
            col = 0;
            text = 0;
        }
    }
    return col + text < cols - 1;
}
}  // namespace

std::string Outer::program(std::string_view bytes) {
    std::string in;
    // Inside a long string sequence (OSC 52, DCS, an APC image): until a
    // byte that could end it arrives, just keep it -- rescanning the whole
    // carry on every read would be quadratic.
    if (carry_.size() > 64 && carry_[0] == '\x1b' && std::string_view("]P_^X").find(carry_[1]) != std::string_view::npos &&
        bytes.find_first_of("\x1b\a") == std::string_view::npos && carry_.size() + bytes.size() < (16u << 20)) {
        carry_.append(bytes);
        return {};
    }
    if (!carry_.empty()) {
        in = std::move(carry_);
        carry_.clear();
        in.append(bytes);
        bytes = in;
    }
    const int pr = program_size().rows;
    std::string out;
    out.reserve(bytes.size() + 16);
    if (bar_floating() && !stays_on_row(bytes, m_->screen.cursor().col.get(), full_.cols)) {
        // The bar sits inside the program's rows: lift it so a scroll can't
        // carry it into scrollback, nor the program's text mix with it.
        out += ui_begin();
        out += term::paint_rows(*m_, bar_, bar_);
        out += ui_end();
        bar_ = -1;
    }
    std::size_t flushed = 0;  // bytes[flushed, i) are passed through but not yet fed
    const auto flush = [&](std::size_t upto) {
        if (upto > flushed) {
            const auto chunk = bytes.substr(flushed, upto - flushed);
            out.append(chunk);
            feed(chunk);
            claim_foreign(chunk);
        }
        flushed = upto;
    };
    const auto origin_on = [&] { return query("\x1b[?6$p").find("?6;1$y") != std::string::npos; };

    std::size_t i = 0;
    while (i < bytes.size()) {
        const auto esc = bytes.find('\x1b', i);
        if (esc == bytes.npos) {
            i = bytes.size();
            break;
        }
        const std::size_t len = seq_len(bytes.substr(esc));
        if (len == 0) {  // incomplete: wait for the rest
            flush(esc);
            carry_.assign(bytes.substr(esc));
            return out;
        }
        const std::string_view seq = bytes.substr(esc, len);
        std::string replacement;
        bool replace = false, after_reset = false;

        const bool csi_ok = seq.size() >= 3 && static_cast<unsigned char>(seq.back()) >= 0x40 && static_cast<unsigned char>(seq.back()) <= 0x7e;
        if (seq[1] == '[' && csi_ok) {
            const Csi c = parse_csi(seq);
            // Keyboard modes are zero's too: the kitty keyboard protocol
            // (CSI > u push, < u pop, = u set) and xterm's XTMODKEYS (CSI > m,
            // CSI > n) change what every key sends. The mirror keeps them, per
            // screen; the terminal is only ever told the state in effect now
            // (CSI = flags u, never a push), so a program that dies -- or a tab
            // you leave -- can't leave Esc and ⌃Q sending escape codes to the
            // next one, or to your shell after zero.
            if (c.inter.empty() && ((c.final == 'u' && (c.marker == '>' || c.marker == '<' || c.marker == '=' || c.marker == '?')) ||
                                    (c.marker == '>' && (c.final == 'm' || c.final == 'n')))) {
                flush(esc);
                if (c.marker != '?') feed(seq);  // (a query: the server's emulator answers it)
                out += sync_keyboard();
                flushed = esc + len;
                i = esc + len;
                continue;
            }
            if (c.marker == '?' && c.inter.empty() && (c.final == 'h' || c.final == 'l')) {
                // Mouse modes are zero's: the program's requests are recorded
                // (fed to the mirror) but its mouse arrives through zero.
                // Fullscreen: so is the alternate screen (zero is on it):
                // the program's switch becomes a repaint of its rows.
                std::string keep;
                bool dropped = false, screen_switch = false;
                for (const auto p : split(c.params, ';')) {
                    const int mode = to_int(p, -1);
                    if (mode == 9 || mode == 1000 || mode == 1001 || mode == 1002 || mode == 1003 || mode == 1005 ||
                        mode == 1006 || mode == 1015 || mode == 1016 || mode == 2029) {
                        dropped = true;
                        continue;
                    }
                    if (fullscreen_ && (mode == 47 || mode == 1047 || mode == 1049)) {
                        dropped = screen_switch = true;
                        continue;
                    }
                    if (mode == 47 || mode == 1047 || mode == 1049) kb_sent_ = {-1, -1};  // the terminal's other screen: its own keyboard flags
                    if (!keep.empty()) keep += ';';
                    keep += p;
                }
                if (dropped) {
                    flush(esc);
                    feed(seq);  // the mirror learns what the program wants
                    if (!keep.empty()) out += "\x1b[?" + keep + c.final;
                    if (screen_switch)  // the screen it switched to, as the mirror has it
                        out += ui_begin() + term::paint_rows(*m_, 0, pr - 1) + ui_end();
                    flushed = esc + len;
                    i = esc + len;
                    continue;
                }
            }
            if (fullscreen_ && !c.marker && c.inter.empty() && c.final == 'J' && to_int(c.params, 0) == 3) {
                // ED 3 would empty the terminal's scrollback -- yours, from
                // before zero: not the program's to clear. (Its own history
                // is zero's, and stays.)
                flush(esc);
                flushed = esc + len;
                i = esc + len;
                continue;
            }
            if (!c.marker && c.inter.empty()) {
                const auto ps = split(c.params, ';');
                if (c.final == 'r') {  // DECSTBM: never let the region include the bar row
                    int t = ps.size() > 0 ? to_int(ps[0], 1) : 1;
                    if (t <= 0) t = 1;
                    int b = ps.size() > 1 ? to_int(ps[1], 0) : 0;
                    const int asked = b <= 0 ? 1 << 30 : b;
                    if (t >= asked) {
                        // invalid as asked: a terminal ignores it, so do we
                        // (clamping it could make it valid)
                        replace = true;
                        replacement.clear();
                    } else if (b <= 0 || b > pr) {
                        b = pr;
                        replace = true;
                        // squeezed to nothing by the bar: ignored too
                        replacement = t < b ? "\x1b[" + std::to_string(t) + ";" + std::to_string(b) + "r" : std::string{};
                    }
                } else if ((c.final == 'H' || c.final == 'f' || c.final == 'd') && !ps.empty() &&
                           to_int(ps[0], 1) > pr) {
                    flush(esc);
                    if (!origin_on()) {  // absolute row past the program's last: clamp to it
                        replace = true;
                        replacement = "\x1b[" + std::to_string(pr);
                        if (c.final != 'd' && ps.size() > 1) replacement += ";" + std::string(ps[1]);
                        replacement += c.final;
                    }
                } else if (c.final == 'e' || c.final == 'B' || c.final == 'E') {
                    // VPR / CUD / CNL: relative moves; below the region
                    // they're bounded by the SCREEN, whose last row is the bar
                    flush(esc);
                    const int n = std::max(1, ps.empty() ? 1 : to_int(ps[0], 1));
                    // (CUD / CNL from inside the region stop at its bottom on
                    // their own -- never past the bar; clamping would move
                    // them below it. VPR isn't bounded by margins.)
                    bool stops = false;
                    if (c.final != 'e') {  // the region, asked of the mirror (DECRQSS)
                        const std::string region_reply = query("\x1bP$qr\x1b\\");  // owns the bytes split() views
                        const auto r = split(dcs_body(region_reply, "1$r"), ';');
                        const int row1 = m_->screen.cursor().row.get() + 1;
                        stops = r.size() >= 2 && row1 >= to_int(r[0], 1) && row1 <= to_int(r[1], pr);
                    }
                    if (!stops && m_->screen.cursor().row.get() + 1 + n > pr && !origin_on()) {
                        replace = true;
                        replacement = "\x1b[" + std::to_string(pr) + (c.final == 'E' ? ";1H" : "d");
                    }
                }
            } else if (c.inter == "!" && c.final == 'p') {
                after_reset = true;  // DECSTR resets the margins
            }
        } else if (seq == "\x1b" "c") {
            after_reset = true;  // RIS
        }

        if (replace) {
            flush(esc);
            out += replacement;
            feed(replacement);
            claim_foreign(replacement);
            flushed = esc + len;
        }
        if (after_reset) {
            flush(esc + len);
            // RIS also leaves the alternate screen zero lives on in fullscreen:
            // back onto it (the program's screen is blank after a reset anyway)
            if (fullscreen_ && seq == "\x1b" "c") out += "\x1b[?1049h\x1b[H\x1b[2J";
            const std::string r = region_keeping_cursor();
            out += r;
            feed(r);
            if (capture_) out += mouse_request(grab_);  // RIS dropped zero's mouse
            kb_sent_ = {-1, -1};                                // ...and reset the keyboard
            bar_ver_ = ~0ull;  // and the bar: draw it again
        }
        i = esc + len;
    }
    // Hold an incomplete UTF-8 character so zero's own drawing can never
    // land in the middle of one.
    const std::size_t tail = utf8_tail(bytes.substr(flushed));
    flush(bytes.size() - tail);
    if (tail) carry_.assign(bytes.substr(bytes.size() - tail));
    out += sync_keyboard();  // (after everything: a screen switch that went by wants that screen's flags)
    return out;
}

std::string Outer::sync_keyboard() {
    if (!m_) return {};
    const int flags = m_->screen.kitty_keyboard_flags(), mok = m_->screen.modify_other_keys();
    std::string out;
    if (flags != kb_sent_.first) out += "\x1b[=" + std::to_string(flags) + ";1u";
    // modifyOtherKeys off: back to the terminal's own setting (no value), not a forced 0
    if (mok != kb_sent_.second) out += mok ? "\x1b[>4;" + std::to_string(mok) + "m" : std::string("\x1b[>4m");
    kb_sent_ = {flags, mok};
    return out;
}

std::string Outer::region_keeping_cursor() const {
    // DECSTBM homes the cursor: put it (and everything else) back.
    const std::string restore = ui_end();
    return "\x1b[1;" + std::to_string(program_size().rows) + "r" + restore;
}

std::string Outer::ui_begin() const {
    const auto& s = m_->screen;
    drew_ = true;  // (this frame has zero's drawing in it: frame() holds the terminal still for it)
    std::string out;
    out += "\x1b[?25l";
    if (s.insert_mode()) out += "\x1b[4l";
    if (query("\x1b[?69$p").find("?69;1$y") != std::string::npos) out += "\x1b[?69l";
    if (query("\x1b[?6$p").find("?6;1$y") != std::string::npos) out += "\x1b[?6l";
    out += "\x1b(B\x0f\x1b[0m";
    return out;
}

std::string Outer::ui_end() const {
    const auto& s = m_->screen;
    // DECCIR: cursor position, wrap flag, origin, GL, designations.
    const std::string cir = query("\x1b[1$w");
    const auto f = split(dcs_body(cir, "1$u"), ';');
    if (f.size() < 10) return "\x1b[0m\x1b[?25h";  // can't happen with toe; stay usable
    const int row = to_int(f[0], 1), col = to_int(f[1], 1);
    const int flags = f[5].empty() ? 0 : (static_cast<unsigned char>(f[5][0]) & 0x3f);
    const bool wrap = flags & 8, origin = flags & 1;
    const bool use_g1 = f[6] == "1";
    const std::string_view desig = f[9];
    const std::string sgr(dcs_body(query("\x1bP$qm\x1b\\"), "1$r"));  // "0;1;31m"
    const bool autowrap = query("\x1b[?7$p").find("?7;1$y") != std::string::npos;
    const bool lrmm = query("\x1b[?69$p").find("?69;1$y") != std::string::npos;

    std::string out;
    int top = 1, left = 1;
    if (lrmm) {
        const std::string margin_reply = query("\x1bP$qs\x1b\\");  // owns the bytes split() views
        const auto m = split(dcs_body(margin_reply, "1$r"), ';');
        out += "\x1b[?69h";
        if (m.size() == 2) {
            left = to_int(m[0], 1);
            out += "\x1b[" + std::string(m[0]) + ";" + std::to_string(to_int(m[1], 1)) + "s";
        }
    }
    if (origin) {
        const std::string region_reply = query("\x1bP$qr\x1b\\");  // owns the bytes split() views
        const auto r = split(dcs_body(region_reply, "1$r"), ';');
        if (!r.empty()) top = to_int(r[0], 1);
        out += "\x1b[?6h";  // homes the cursor; positioned next
    }
    const int rr = origin ? row - top + 1 : row;
    const int cc = (origin && lrmm) ? col - left + 1 : col;
    if (wrap && autowrap) {
        // Re-create the pending wrap the way a terminal does: by writing the
        // last column's glyph again (charset is ASCII, IRM is off here).
        int pcol = col;
        const auto cells = s.row(toe::Row{row - 1});
        if (pcol >= 2 && static_cast<std::size_t>(pcol - 1) < cells.size() && cells[static_cast<std::size_t>(pcol - 1)].spacer())
            --pcol;
        out += cup(rr, cc - (col - pcol));
        if (static_cast<std::size_t>(pcol - 1) < cells.size()) {
            const auto& cell = cells[static_cast<std::size_t>(pcol - 1)];
            out += term::sgr_for(cell.pen);
            term::append_utf8(out, cell.cp < 0x20 ? U' ' : cell.cp);
            for (char32_t mk : s.marks_of(cell)) term::append_utf8(out, mk);
        }
    } else {
        out += cup(rr, cc);
    }
    out += "\x1b[" + (sgr.empty() ? std::string("0m") : sgr);
    if (s.insert_mode()) out += "\x1b[4h";
    out += "\x1b(";
    out += (desig.size() > 0 && desig[0] == '0') ? '0' : 'B';
    out += "\x1b)";
    out += (desig.size() > 1 && desig[1] == '0') ? '0' : 'B';
    out += use_g1 ? '\x0e' : '\x0f';
    if (s.cursor_shown()) out += "\x1b[?25h";
    return out;
}

std::string Outer::frame(std::string body) const {
    if (body.empty()) return body;
    // Only a frame zero drew into (the bar, the menu) needs the terminal to
    // hold still while it lands. Plain program output goes as it came -- a
    // typed key's echo is the key, byte for byte, as in a native terminal.
    if (!std::exchange(drew_, false)) return body;
    std::string out = "\x1b[?2026h";
    out += body;
    if (!m_ || !m_->screen.sync_active()) out += "\x1b[?2026l";
    return out;
}

std::string Outer::restore_rows(int top, int bottom) const {
    top = std::max(top, fullscreen_ || covered_ ? 0 : foreign());  // (never over what the terminal showed before zero)
    if (top > bottom) return {};
    return term::paint_rows(*m_, top, std::min(bottom, full_.rows - 1));
}

void Outer::set_foreign(int rows) {
    foreign_ = std::max(0, rows);
    foreign_pushed_ = m_ ? m_->screen.pushed_rows() : 0;
}

int Outer::foreign() const {
    if (!m_ || foreign_ <= 0) return 0;
    const std::uint64_t gone = m_->screen.pushed_rows() - foreign_pushed_;  // scrolled up into the scrollback since
    return gone >= static_cast<std::uint64_t>(foreign_) ? 0 : foreign_ - static_cast<int>(gone);
}

std::string Outer::adopt() {
    const int f = foreign();
    if (f <= 0 || fullscreen_ || covered_ || !m_) return {};
    // At the region's last row, f line feeds: the terminal scrolls the region
    // (top-anchored: into its scrollback) -- the foreign rows go up, kept.
    // Then the program's rows, as the mirror has them, where they belong.
    const int pr = program_size().rows;
    std::string out = ui_begin() + cup(pr, 1);
    out.append(static_cast<std::size_t>(f), '\n');
    set_foreign(0);
    out += term::paint_rows(*m_, 0, pr - 1) + ui_end();
    bar_ver_ = ~0ull;
    return out;
}

std::string Outer::set_covered(bool on) {
    if (on == covered_) return {};
    if (on) {
        if (fullscreen_ || !m_ || m_->screen.on_alt_screen()) return {};  // the window's already zero's to paint
        covered_ = true;
        cover_bar_ = bar_;
        bar_ver_ = ~0ull;
        return "\x1b[?1049h\x1b[H\x1b[2J";
    }
    covered_ = false;
    // your screen, as it was (the terminal kept it); the region and keyboard
    // as zero had them (some terminals keep those per screen)
    std::string out = "\x1b[?1049l" + region_keeping_cursor();
    bar_ = cover_bar_;
    bar_ver_ = ~0ull;
    kb_sent_ = {-1, -1};
    out += sync_keyboard();
    return out;
}

std::string Outer::set_capture(bool on) {
    const Grab want = !on ? Grab::off : passive_ && passive_ok() ? Grab::passive : Grab::full;
    if (want == grab_) return {};
    grab_ = want;
    capture_ = on;
    return mouse_request(want);
}

bool Outer::passive_ok() const {
    // a program that wants the mouse (vim, htop) wants its wheel too, and a
    // full-screen program has no scrollback to give the wheel to
    return m_ && !need_wheel_ && !covered_ && !fullscreen_ && !m_->screen.on_alt_screen() &&
           m_->screen.mouse_mode() == toe::term::Screen::MouseMode::off;
}

std::string Outer::refresh_capture() {
    if (grab_ == Grab::off) return {};
    return set_capture(true);
}

std::string Outer::mouse_request(Grab g) const {
    // Everything off first: terminals keep the last mode set, and a stale
    // encoding would garble the reports zero parses.
    std::string out = std::string(passive_ ? "\x1b[?2029l" : "") + "\x1b[?1003l\x1b[?1002l\x1b[?1000l\x1b[?9l\x1b[?1005l\x1b[?1015l\x1b[?1016l";
    if (g == Grab::off) return out + "\x1b[?1006l";
    // passive: clicks and motion to zero, the wheel and selection stay the terminal's
    if (g == Grab::passive) return out + "\x1b[?2029;1003h";
    // 1000, 1002, 1003 in turn: each replaces the last, so a terminal that
    // doesn't know any-motion still keeps drags, and one that knows neither
    // still sends clicks. SGR where there is SGR; zero reads the classic
    // encoding too, for terminals without it (the Linux console).
    out += "\x1b[?1000h\x1b[?1002h\x1b[?1003h";
    if (!legacy_) out += "\x1b[?1006h";
    return out;
}

std::string Outer::mouse_for_program(int b, int x, int y, bool release) const {
    using MM = toe::term::Screen::MouseMode;
    if (!m_) return {};
    const auto& s = m_->screen;
    const MM mode = s.mouse_mode();
    if (mode == MM::off) return {};
    const bool motion = b & 32, wheel = (b & 64) && !(b & 128);
    const bool held = (b & 3) != 3;  // motion with a button down
    if (motion && !wheel) {
        if (mode == MM::any) {
        } else if (mode == MM::button) {
            if (!held) return {};
        } else {
            return {};
        }
    }
    if (mode == MM::x10 && (release || wheel)) return {};
    // the legacy encodings put a coordinate in one byte (32 + n): past 223 it
    // can't be said, and xterm sends nothing (UTF-8 mode 1005 goes further)
    if (s.mouse_encoding() != 1005 && s.mouse_encoding() != 1006 && s.mouse_encoding() != 1015 && s.mouse_encoding() != 1016 &&
        (x > 223 || y > 223 || x < 1 || y < 1))
        return {};
    if (mode == MM::x10) b &= 3;  // X10: no modifiers
    switch (s.mouse_encoding()) {
        case 1006:
            return "\x1b[<" + std::to_string(b) + ";" + std::to_string(x) + ";" + std::to_string(y) + (release ? "m" : "M");
        case 1015:
            return "\x1b[" + std::to_string(32 + (release && !wheel ? (b & ~3) | 3 : b)) + ";" + std::to_string(x) + ";" + std::to_string(y) + "M";
        case 1016:  // SGR-pixels: zero only knows cells; report the cell's corner
            return "\x1b[<" + std::to_string(b) + ";" + std::to_string(x) + ";" + std::to_string(y) + (release ? "m" : "M");
        default: {
            // X10 / normal / UTF-8 (1005) bytes: release is button 3
            const int code = 32 + (release && !wheel ? (b & ~3) | 3 : b);
            std::string out = "\x1b[M";
            out += static_cast<char>(code);
            const auto coord = [&](int v) {
                v += 32;
                if (s.mouse_encoding() == 1005) {
                    term::append_utf8(out, static_cast<char32_t>(v));
                } else {
                    out += static_cast<char>(std::min(v, 255));
                }
            };
            coord(x);
            coord(y);
            return out;
        }
    }
}

std::string Outer::paint_selection(Span s) const {
    return term::paint_selection(*m_, {s.r0, s.c0, std::min(s.r1, program_size().rows - 1), s.c1, s.block, s.left, s.right});
}
std::string Outer::selection_text(Span s) const {
    return term::selection_text(*m_, {s.r0, s.c0, std::min(s.r1, program_size().rows - 1), s.c1, s.block, s.left, s.right});
}
Outer::Span Outer::word_at(int row, int col) const {
    const auto w = term::word_at(*m_, row, col);
    return {w.r0, w.c0, w.r1, w.c1};
}
bool Outer::wrapped(int row) const { return m_ && row >= 0 && row < full_.rows && m_->screen.wrapped_abs(m_->screen.viewport_to_abs(row)); }
std::uint64_t Outer::pushed_rows() const { return m_ ? m_->screen.pushed_rows() : 0; }

std::optional<Outer::Link> Outer::link_at(int row, int col) const {
    if (!m_ || row < 0 || row >= program_size().rows || col < 0 || col >= full_.cols) return std::nullopt;
    const auto& s = m_->screen;
    const auto cells = s.row(toe::Row{row});
    const int n = static_cast<int>(cells.size());
    if (col >= n) return std::nullopt;
    // an OSC 8 hyperlink: the run of cells carrying its id
    if (const std::uint16_t id = cells[static_cast<std::size_t>(col)].link; id != 0) {
        const std::string_view url = s.link_at(row, col);
        if (url.empty()) return std::nullopt;
        int a = col, b = col;
        while (a > 0 && cells[static_cast<std::size_t>(a - 1)].link == id) --a;
        while (b + 1 < n && cells[static_cast<std::size_t>(b + 1)].link == id) ++b;
        return Link{std::string(url), {row, a, row, b}};
    }
    // a URL written as text: find where it starts and ends on this row
    const std::string url(s.url_at(row, col));
    if (url.empty()) return std::nullopt;
    int a = col, b = col;
    while (a > 0 && s.url_at(row, a - 1) == url) --a;
    while (b + 1 < n && s.url_at(row, b + 1) == url) ++b;
    return Link{url, {row, a, row, b}};
}

std::string Outer::paint_link(Span s) const { return term::paint_underline(*m_, {s.r0, s.c0, s.r1, s.c1}); }

}  // namespace zero::client
