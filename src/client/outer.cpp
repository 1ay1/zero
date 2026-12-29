#include "zero/client/outer.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <variant>
#include <vector>

#include <toe/input/mouse.hpp>  // a click for the program, as it asked for it
#include <toe/term/paint.hpp>
#include <toe/term/update.hpp>
#include <toe/vt/sequence.hpp>  // where sequences end, what a CSI says

#include "zero/term/snapshot.hpp"

namespace zero::client {

using R = maya::TtyModes;  // the real terminal's requests are maya's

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

// Parameter n of a CSI's params (to_int's overflow rule, not toe's default).
int arg(std::string_view params, std::size_t n, int dflt = 0) {
    std::size_t at = 0;
    for (std::size_t k = 0; k < n; ++k) {
        at = params.find(';', at);
        if (at == params.npos) return dflt;
        ++at;
    }
    const auto end = params.find_first_of(";:", at);
    return to_int(params.substr(at, end == params.npos ? params.npos : end - at), dflt);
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

std::string Outer::attach(proto::Size full, int cursor_row, bool fullscreen, bool already) {
    full_ = full;
    fullscreen_ = fullscreen;
    toe::term::Config cfg;
    // A little history: as the terminal does, a resize pushes rows up into it
    // and pulls them back down -- the mirror needs them to know where the
    // terminal's screen now starts (resize_moved()).
    cfg.scrollback_lines = 512;
    // ...but it never pulls them back down: inline, a bigger window is more
    // room under your prompt, and any rows the terminal itself pulled down
    // go up again (push_up) -- so the scrollback stays exactly as it was.
    cfg.pull_history_on_resize = false;
    cfg.allow_resize_requests = false;
    cfg.clipboard_host = true;  // (it keeps the paste mode the program set; what it asks goes by the server)
    m_ = std::make_unique<toe::term::Model>(cfg, toe::Extent{full.cols, full.rows});
    // (So little stays as it is, in the rows it scrolled up in: packing each
    // line to save memory cost a third of what the mirror costs.)
    m_->screen.set_history_spill(false);
    carry_.clear();

    std::string out;
    if (fullscreen) {  // the whole window, on the alternate screen
        const std::string setup = R::region(0, program_size().rows - 1) + "\x1b[H";
        // (already: the zero before this one is there now -- entering it again would clear it)
        out = (already ? std::string{} : std::string(R::enter_alt_screen())) + setup;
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
    const std::string setup = R::region(0, program_size().rows - 1) + cup(r + 1, 1);
    out += setup;
    feed(setup);
    bar_ver_ = ~0ull;  // draw the bar
    return out;
}

std::string Outer::resize(proto::Size full) {
    full_ = full;
    if (!m_) return attach(full, full.rows - 1);
    // The terminal reflows with the bar on its row -- as wide as the window:
    // narrower, it wraps, and pushes the program's lines a row further up into
    // the scrollback. The mirror holds only the program's rows; so it reflows
    // the same, the bar goes in first (blanks on a ground, as wide as it is:
    // what wraps is how wide it is, not what it says), and the region goes:
    // a terminal reflows its whole screen (the region is set again after). How far the screen moved against the scrollback goes to the server
    // with the new size, so its copy of the tab moves as far (Resize::moved).
    resize_moved_ = 0;
    const bool inline_bar = !fullscreen_ && !m_->screen.on_alt_screen() && bar_ >= 0 && bar_ < m_->screen.size().rows;  // (the old size)
    if (inline_bar)
        feed("\x1b" "7\x1b[r" + cup(bar_ + 1, 1) + "\x1b[0;48;5;0m" + std::string(static_cast<std::size_t>(m_->screen.size().cols), ' ') + "\x1b[0m\x1b" "8");
    const std::int64_t top = term::screen_top(*m_);
    toe::term::resize(*m_, toe::Extent{full.cols, full.rows});
    resize_row_ = m_->screen.cursor().row.get();  // (where the terminal's cursor should be now, before zero moves it)
    if (inline_bar) {
        resize_moved_ = term::rows_moved_by_resize(*m_, top);
        // rows from before zero the reflow pushed up are in the scrollback now
        if (resize_moved_ > 0 && foreign() > 0) set_foreign(foreign() - resize_moved_);
        // what's under the cursor now is the bar, rewrapped: gone from the
        // mirror (the terminal's goes once it said where its cursor is:
        // erase_under, and the server's repaint brings back any program row)
        const auto cur = m_->screen.cursor();
        if (cur.row.get() + 1 < full.rows)
            feed("\x1b[0m" + cup(cur.row.get() + 2, 1) + "\x1b[J" + cup(cur.row.get() + 1, cur.col.get() + 1));
    }
    const std::string region = R::region(0, program_size().rows - 1);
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
    // Leaving the inline screen with rows of yours above zero still on it
    // (what you had before zero): up into the scrollback first, kept. Coming
    // back, the tab is painted for inline from its top row -- over them.
    std::string out = on ? adopt() : std::string{};
    fullscreen_ = on;
    const int pr = program_size().rows;
    if (on) {
        // Off the inline screen: the bar comes off it first, and the cursor
        // waits on its row -- the terminal keeps that screen, and gives it
        // back when zero leaves fullscreen (a detach from a split tab, say):
        // your prompt then goes right under the output, no bar left behind.
        if (bar_ >= 0 && !m_->screen.on_alt_screen()) out += R::no_region() + cup(bar_ + 1, 1) + "\x1b[0m\x1b[2K";
        out += R::enter_alt_screen();  // onto the alternate screen (the terminal keeps what was there)
    } else if (!m_->screen.on_alt_screen()) {
        out += R::leave_alt_screen();  // back to the normal screen and its scrollback
    }
    // Only the switch: the server follows every switch with the tab painted
    // for the new mode (repainting the mirror here would show, for a moment,
    // what the old mode had -- a split's border on the inline screen).
    out += ui_begin() + R::region(0, pr - 1) + ui_end();
    bar_ = -1;
    bar_ver_ = ~0ull;
    return out;
}

std::string Outer::detach() {
    // (SharedTty::release resets every mode after this; here: where things go)
    if (fullscreen_) {
        // give the window back as it was before zero took it
        return "\x1b[?2026l" + std::string(R::no_region()) + std::string(R::leave_alt_screen());
    }
    // Drop the region (homes the cursor), then clear the bar's row and leave
    // the cursor on it: the shell's prompt goes right under the program's
    // last line, inline, wherever that is.
    std::string out = "\x1b[?2026l";  // (a frame left open would hold all this back)
    if (covered_) {  // (off zero's cover first: your screen, as it was)
        out += R::leave_alt_screen();
        covered_ = false;
        bar_ = cover_bar_;
    }
    out += R::no_region();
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
/// CUB, CUF, CHA, a CUP to this same row, cursor show/hide/blink) such as a
/// shell's syntax-highlighted echo -- or ConPTY's, which wraps every frame in
/// ?25l ... ?25h and places the cursor with CUP. Bytes over-count wide
/// characters, which only errs toward "unsafe".
bool stays_on_row(std::string_view b, int row, int col, int cols) {
    int text = 0;  // columns the cursor may advance (counted generously)
    for (std::size_t i = 0; i < b.size(); ++i) {
        const auto u = static_cast<unsigned char>(b[i]);
        if (u == '\n' || u == '\v' || u == '\f') return false;
        if (u == 0x1b) {
            if (i + 1 >= b.size() || b[i + 1] != '[') return false;
            const bool priv = i + 2 < b.size() && b[i + 2] == '?';
            const std::size_t p0 = i + 2 + (priv ? 1 : 0);
            std::size_t j = p0;
            while (j < b.size() && ((b[j] >= '0' && b[j] <= '9') || b[j] == ';' || b[j] == ':')) ++j;
            if (j >= b.size()) return false;
            const std::string_view params = b.substr(p0, j - p0);
            const char f = b[j];
            i = j;
            if (priv) {  // only the cursor's look: visible, blinking
                if ((f != 'h' && f != 'l') || (params != "25" && params != "12")) return false;
                continue;
            }
            const auto num = [&](std::size_t k, int dflt) {  // the k-th parameter (0-based)
                std::size_t s = 0;
                for (; k > 0; --k) {
                    s = params.find(';', s);
                    if (s == std::string_view::npos) return dflt;
                    ++s;
                }
                int v = 0;
                bool any = false;
                for (; s < params.size() && params[s] >= '0' && params[s] <= '9'; ++s) v = v * 10 + (params[s] - '0'), any = true;
                return any && v > 0 ? std::min(v, 9999) : dflt;
            };
            if (f == 'H' || f == 'f') {  // CUP: row-local only when it stays on this row
                if (num(0, 1) - 1 != row) return false;
                col = num(1, 1) - 1;
                text = 0;
            } else if (f == 'G') {      // CHA
                col = num(0, 1) - 1;
                text = 0;
            } else if (f == 'C') {      // CUF
                text += num(0, 1);
            } else if (!std::string_view("mKX@PD").contains(f)) {
                return false;
            }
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

void Outer::program_into(std::string& out, std::string_view bytes) {
    std::string in;
    // Inside a long string sequence (OSC 52, DCS, an APC image): until a
    // byte that could end it arrives, just keep it -- rescanning the whole
    // carry on every read would be quadratic.
    if (carry_.size() > 64 && carry_[0] == '\x1b' && toe::vt::opens_string(carry_[1]) &&
        bytes.find_first_of("\x1b\a") == std::string_view::npos && carry_.size() + bytes.size() < toe::vt::kMaxString) {
        carry_.append(bytes);
        return;
    }
    if (!carry_.empty()) {
        in = std::move(carry_);
        carry_.clear();
        in.append(bytes);
        bytes = in;
    }
    const int pr = program_size().rows;

    out.reserve(out.size() + bytes.size() + 16);
    if (bar_floating() && !stays_on_row(bytes, m_->screen.cursor().row.get(), m_->screen.cursor().col.get(), full_.cols)) {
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

    std::size_t i = 0;
    while (i < bytes.size()) {
        const auto esc = bytes.find('\x1b', i);
        if (esc == bytes.npos) {
            i = bytes.size();
            break;
        }
        const std::size_t len = toe::vt::sequence_length(bytes.substr(esc));
        if (len == 0) {  // incomplete: wait for the rest
            flush(esc);
            carry_.assign(bytes.substr(esc));
            return;
        }
        const std::string_view seq = bytes.substr(esc, len);
        std::string replacement;
        bool replace = false, after_reset = false;

        // Nearly every sequence a program writes is one zero passes as is (SGR
        // above all: a colourful log is mostly those). Only these finals can be
        // one zero acts on; anything else costs a byte compare, nothing more.
        const char fin = seq.back();
        const bool maybe = seq.size() >= 3 && seq[1] == '[' &&
                           (fin == 'u' || fin == 'm' || fin == 'n' || fin == 'h' || fin == 'l' || fin == 'J' || fin == 'r' ||
                            fin == 'H' || fin == 'f' || fin == 'd' || fin == 'e' || fin == 'B' || fin == 'E' || fin == 'p');
        if (fin == 'm' && seq.size() >= 3 && seq[2] != '>') {  // SGR: always the program's
            i = esc + len;
            continue;
        }
        if (maybe && toe::vt::is_csi(seq)) {
            const toe::vt::Csi c = toe::vt::split_csi(seq);
            // Keyboard modes are zero's too: the kitty keyboard protocol
            // (CSI > u push, < u pop, = u set) and xterm's XTMODKEYS (CSI > m,
            // CSI > n) change what every key sends. The mirror keeps them, per
            // screen; the terminal is only ever told the state in effect now
            // (CSI = flags u, never a push), so a program that dies -- or a tab
            // you leave -- can't leave Esc and ⌃Q sending escape codes to the
            // next one, or to your shell after zero.
            if (c.intermediates.empty() && ((c.final == 'u' && (c.marker == '>' || c.marker == '<' || c.marker == '=' || c.marker == '?')) ||
                                    (c.marker == '>' && (c.final == 'm' || c.final == 'n')))) {
                flush(esc);
                if (c.marker != '?') feed(seq);  // (a query: the server's emulator answers it)
                out += sync_keyboard();
                flushed = esc + len;
                i = esc + len;
                continue;
            }
            if (c.marker == '?' && c.intermediates.empty() && (c.final == 'h' || c.final == 'l')) {
                // Mouse modes are zero's: the program's requests are recorded
                // (fed to the mirror) but its mouse arrives through zero.
                // Focus reports too (1004): zero keeps them on for itself, and
                // a program switching them off as it exits (vim does) would
                // leave zero deaf to your coming back.
                // Fullscreen: so is the alternate screen (zero is on it):
                // the program's switch becomes a repaint of its rows.
                std::string keep;
                bool dropped = false, screen_switch = false;
                for (std::size_t k = 0, e; k <= c.params.size(); k = e + 1) {
                    e = c.params.find(';', k);
                    if (e == std::string_view::npos) e = c.params.size();
                    const std::string_view p = c.params.substr(k, e - k);
                    const int mode = to_int(p, -1);
                    if (mode == 9 || mode == 1000 || mode == 1001 || mode == 1002 || mode == 1003 || mode == 1005 ||
                        mode == 1006 || mode == 1015 || mode == 1016 || mode == 2029 || mode == 1004) {
                        dropped = true;
                        continue;
                    }
                    // win32-input-mode: every Windows tab's ConPTY asks ITS host (zero's
                    // server) for it as it starts. Passed on, it would switch YOUR
                    // console to sending zero key records -- Backspace as ^H (Ctrl+
                    // Backspace to the shell), arrows lost. Not the terminal's to hear.
                    if (mode == 9001) {
                        dropped = true;
                        continue;
                    }
                    if (fullscreen_ && (mode == 47 || mode == 1047 || mode == 1049)) {
                        dropped = screen_switch = true;
                        continue;
                    }
                    if (mode == 47 || mode == 1047 || mode == 1049) modes_.forget_keyboard();  // the terminal's other screen: its own keyboard flags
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
                if (c.final == 'l' && c.params == "2026") {
                    // The program's frame ends: marked, so frame() can hold
                    // it until zero's drawing after it has landed too (its
                    // \e[J may have taken the bar). Unmarked if nothing follows.
                    flush(esc);
                    feed(seq);
                    out += kProgramFrameEnd;
                    flushed = esc + len;
                    i = esc + len;
                    continue;
                }
            }
            if (!c.marker && c.intermediates.empty() && c.final == 'J' && arg(c.params, 0, 0) == 3) {
                // ED 3 would empty the terminal's scrollback: yours from before
                // zero, and -- inline -- every tab's journal, not this one's to
                // clear (`clear` sends it on most systems). Its screen clears
                // (ED 2, sent with it); the history stays. Fullscreen, the tab's
                // own history is zero's and stays too.
                flush(esc);
                flushed = esc + len;
                i = esc + len;
                continue;
            }
            if (!c.marker && c.intermediates.empty()) {
                const auto nparams = c.params.empty() ? 0u : static_cast<std::size_t>(std::ranges::count(c.params, ';')) + 1;
                if (c.final == 'r') {  // DECSTBM: never let the region include the bar row
                    int t = arg(c.params, 0, 1);
                    if (t <= 0) t = 1;
                    int b = arg(c.params, 1, 0);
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
                } else if ((c.final == 'H' || c.final == 'f' || c.final == 'd') && nparams > 0 &&
                           arg(c.params, 0, 1) > pr) {
                    flush(esc);
                    if (!m_->screen.cursor_state().origin) {  // absolute row past the program's last: clamp to it
                        replace = true;
                        replacement = "\x1b[" + std::to_string(pr);
                        if (c.final != 'd' && nparams > 1) replacement += ";" + std::to_string(arg(c.params, 1, 1));
                        replacement += c.final;
                    }
                } else if (c.final == 'e' || c.final == 'B' || c.final == 'E') {
                    // VPR / CUD / CNL: relative moves; below the region
                    // they're bounded by the SCREEN, whose last row is the bar
                    flush(esc);
                    const int n = std::max(1, arg(c.params, 0, 1));
                    const auto st = m_->screen.cursor_state();
                    const int row = st.pos.row.get();
                    // (CUD / CNL from inside the region stop at its bottom on
                    // their own -- never past the bar; clamping would move
                    // them below it. VPR isn't bounded by margins.)
                    const bool stops = c.final != 'e' && row >= st.top && row <= st.bottom;
                    if (!stops && row + 1 + n > pr && !st.origin) {
                        replace = true;
                        replacement = "\x1b[" + std::to_string(pr) + (c.final == 'E' ? ";1H" : "d");
                    }
                }
            } else if (c.intermediates == "!" && c.final == 'p') {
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
            if (fullscreen_ && seq == "\x1b" "c") out += R::enter_alt_screen();
            const std::string r = region_keeping_cursor();
            out += r;
            feed(r);
            modes_.forget();                                   // RIS dropped zero's mouse and reset the keyboard
            if (capture_) out += set_capture(true);
            out += "\x1b[?1004h";  // (and zero's focus reports)
            bar_ver_ = ~0ull;  // and the bar: draw it again
        }
        i = esc + len;
    }
    // Hold an incomplete UTF-8 character so zero's own drawing can never
    // land in the middle of one.
    const std::size_t tail = toe::vt::incomplete_utf8_tail(bytes.substr(flushed));
    flush(bytes.size() - tail);
    if (tail) carry_.assign(bytes.substr(bytes.size() - tail));
    out += sync_keyboard();  // (after everything: a screen switch that went by wants that screen's flags)
    return;
}

std::string Outer::program(std::string_view bytes) {
    std::string out;
    program_into(out, bytes);
    return out;
}

std::string Outer::sync_keyboard() {
    if (!m_) return {};
    return modes_.keyboard(m_->screen.kitty_keyboard_flags(), m_->screen.modify_other_keys());
}

std::string Outer::region_keeping_cursor() const {
    // DECSTBM homes the cursor: put it (and everything else) back.
    const std::string restore = ui_end();
    return R::region(0, program_size().rows - 1) + restore;
}

std::string Outer::ui_begin() const {
    drew_ = true;  // (this frame has zero's drawing in it: frame() holds the terminal still for it)
    std::string out;
    toe::term::neutral_state(out, m_->screen);
    return out;
}

std::string Outer::ui_end() const {
    // back to exactly where the program left the terminal: what the mirror
    // holds, restored by toe -- the program's own saved cursor untouched
    std::string out;
    toe::term::paint_cursor_state(out, m_->screen);
    return out;
}

std::string Outer::shift_rows(int top, int rows, int by) const {
    if (!fullscreen_ || !m_ || by == 0 || rows <= std::abs(by)) return {};
    // (IL / DL in a region: every terminal has them)
    const auto st = m_->screen.cursor_state();
    return R::region(top, top + rows - 1) + cup(top + 1, 1) + "\x1b[" + std::to_string(std::abs(by)) + (by > 0 ? 'L' : 'M') + R::region(st.top, st.bottom);
}

std::string Outer::frame(std::string body) const {
    if (body.empty()) return body;
    // Only a frame zero drew into (the bar, the menu) needs the terminal to
    // hold still while it lands. Plain program output goes as it came -- a
    // typed key's echo is the key, byte for byte, as in a native terminal.
    // The body is the program's bytes, then zero's drawing. A program frame
    // that ends in it (agentty's redraw: ...\e[J\e[?2026l) must not end
    // before zero's drawing lands: its \e[J may have taken the bar, and the
    // terminal would show that until zero's repaint. program_into marked the
    // program's own ends (kProgramFrameEnd); the last one, when zero drew
    // after it and the program didn't open another, moves to the very end.
    const bool zero_drew = std::exchange(drew_, false);
    std::string_view mark = kProgramFrameEnd;
    const auto last = body.rfind(mark);
    const bool hold = zero_drew && last != std::string::npos && body.find("\x1b[?2026h", last) == std::string::npos;
    for (std::size_t at = body.find(mark); at != std::string::npos; at = body.find(mark, at)) {
        if (hold && at == body.rfind(mark)) body.erase(at, mark.size());
        else body.replace(at, mark.size(), "\x1b[?2026l");
    }
    if (!zero_drew) return body;
    return R::frame(body, m_ && m_->screen.sync_active());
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

std::string Outer::erase_under(int row) {
    if (!m_ || fullscreen_ || covered_ || row + 1 >= full_.rows) return {};
    return ui_begin() + "\x1b[0m" + cup(row + 2, 1) + "\x1b[J" + ui_end();
}

std::string Outer::push_up(int rows) {
    if (rows <= 0 || !m_ || fullscreen_ || covered_) return {};
    // At the region's last row, line feeds: the region scrolls (top-anchored:
    // into the scrollback), the bar under it stays. Then back where it was.
    const int pr = program_size().rows;
    return ui_begin() + cup(pr, 1) + std::string(static_cast<std::size_t>(std::min(rows, pr)), '\n') + ui_end();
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
        return std::string(R::enter_alt_screen());
    }
    covered_ = false;
    // your screen, as it was (the terminal kept it); the region and keyboard
    // as zero had them (some terminals keep those per screen)
    std::string out = std::string(R::leave_alt_screen()) + region_keeping_cursor();
    bar_ = cover_bar_;
    bar_ver_ = ~0ull;
    modes_.forget_keyboard();
    out += sync_keyboard();
    return out;
}

std::string Outer::set_capture(bool on) {
    using M = maya::TtyModes::Mouse;
    capture_ = on;
    return modes_.mouse(!on ? M::off : passive_ && passive_ok() ? M::passive : M::full);
}

bool Outer::passive_ok() const {
    // a program that wants the mouse (vim, htop) wants its wheel too, and a
    // full-screen program has no scrollback to give the wheel to
    return m_ && !need_wheel_ && !covered_ && !fullscreen_ && !m_->screen.on_alt_screen() &&
           m_->screen.mouse_mode() == toe::term::Screen::MouseMode::off;
}

std::string Outer::refresh_capture() {
    if (modes_.mouse() == maya::TtyModes::Mouse::off) return {};
    return set_capture(true);
}

std::string Outer::mouse_for_program(int b, int x, int y, bool release) const {
    if (!m_) return {};
    toe::MouseBuf buf;
    const auto bytes = toe::encode_mouse({b, x, y, release}, m_->screen.mouse_context(), buf);
    return std::string(bytes.data(), bytes.size());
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
