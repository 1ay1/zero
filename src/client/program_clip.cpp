// The clipboard, for the programs in the tabs: a read or a write the server
// passed on (proto::ClipAsk, ClipPut), done with the clipboard you have here.
//
//   - A terminal that speaks OSC 5522 (kitty, hand: any type, images and
//     files too) is asked, and decides what a program may see -- as for a
//     program run straight in it.
//   - Any other: text by OSC 52, if it answers. Its desktop's own tools
//     (wl-paste, xclip, pbpaste) read the rest, images included, but only
//     right after a paste key: a program -- it may be one far away, over ssh
//     -- never reads the clipboard because it felt like it.

#include <toe/term/clipboard.hpp>

#include "program_detail.hpp"

namespace zero::client::detail {

namespace mp = maya::platform;
using namespace std::chrono_literals;

namespace {

constexpr std::size_t kClipMax = 60u << 20;        // the most one answer carries (a frame's)
constexpr std::int64_t kPasteGrantMs = 3000;       // a paste key lets a program read for this long

const char* env_or_null(const char* k) {
    const char* v = std::getenv(k);
    return v && *v ? v : nullptr;
}

/// Is `list`'s entry the type `want`? (text goes by several names)
bool is_text(std::string_view t) {
    return t == "text/plain" || t.starts_with("text/plain;") || t == "UTF8_STRING" || t == "STRING" || t == "TEXT";
}

// ── this machine's clipboard, by its own tools ─────────────────────────────

/// `argv`'s output, or nothing: it failed, took over 3 s, or said too much.
/// (On a task's thread: it may wait.)
std::optional<std::string> output_of(std::vector<std::string> argv) {
    mp::process_spec spec;
    spec.argv = std::move(argv);
    spec.stdin_from = spec.stderr_to = mp::stream_to::null;
    spec.stdout_to = mp::stream_to::pipe;
    spec.new_session = true;
    auto proc = mp::native_process::spawn(spec);
    if (!proc) return std::nullopt;
    const auto h = proc->stdout_handle();
    auto loop = mp::native_reactor::create();
    if (!h || !loop) return std::nullopt;
    auto reg = loop->watch(h->get(), mp::interest::read, 1);
    if (!reg) return std::nullopt;
    std::string out;
    std::vector<char> buf(64u << 10);
    const auto until = std::chrono::steady_clock::now() + 3s;
    for (;;) {
        const auto n = mp::read_some_from(*h, buf.data(), buf.size());
        if (n && *n == 0) break;
        if (n) {
            out.append(buf.data(), *n);
            if (out.size() > kClipMax) return std::nullopt;
            continue;
        }
        if (n.error().code != std::errc::operation_would_block) break;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        if (left <= 0ms) return std::nullopt;  // (~process stops it)
        if (auto r = loop->wait(left); !r) return std::nullopt;
    }
    { const auto done = std::move(*reg); }  // (watched no more)
    auto ended = loop->watch(proc->exit_handle().get(), mp::interest::read, 2);
    if (!ended) return std::nullopt;
    if (auto r = loop->wait(1s); !r || r->timeout) return std::nullopt;
    const auto st = proc->reap();
    if (!st || !st->ok()) return std::nullopt;
    return out;
}

enum class Tool : std::uint8_t { none, wayland, x11, mac };

/// What reads the clipboard here. None over ssh: that is another machine's.
Tool tool_here() {
    if (env_or_null("SSH_CONNECTION") || env_or_null("ZERO_NO_CLIPBOARD_TOOLS")) return Tool::none;
#if MAYA_OS_APPLE
    return Tool::mac;
#elif MAYA_OS_WINDOWS
    return Tool::none;
#else
    if (env_or_null("WAYLAND_DISPLAY") && !mp::find_program("wl-paste").empty()) return Tool::wayland;
    if (env_or_null("DISPLAY") && !mp::find_program("xclip").empty()) return Tool::x11;
    return Tool::none;
#endif
}

std::vector<std::string> list_types(Tool t, bool primary) {
    std::vector<std::string> out;
    if (t == Tool::mac) return {"text/plain"};
    std::vector<std::string> argv = t == Tool::wayland ? std::vector<std::string>{"wl-paste", "--list-types"}
                                                       : std::vector<std::string>{"xclip", "-o", "-selection", primary ? "primary" : "clipboard", "-t", "TARGETS"};
    if (t == Tool::wayland && primary) argv.push_back("--primary");
    std::istringstream in(output_of(std::move(argv)).value_or(""));
    for (std::string line; std::getline(in, line);)
        if (!line.empty()) out.push_back(std::move(line));
    return out;
}

std::optional<std::string> read_type(Tool t, bool primary, const std::string& type) {
    if (t == Tool::mac) return output_of({"/usr/bin/pbpaste"});
    if (t == Tool::x11) return output_of({"xclip", "-o", "-selection", primary ? "primary" : "clipboard", "-t", type});
    std::vector<std::string> argv{"wl-paste", "--no-newline", "--type", type};
    if (primary) argv.push_back("--primary");
    return output_of(std::move(argv));
}

/// A read, on its own thread. `.`: which types there are.
void read_tool(maya::Sink<Client::Msg> done, std::uint32_t id, Tool t, bool primary, std::vector<std::string> want) {
    ClipRead r{id, {}};
    const auto have = list_types(t, primary);
    if (want.size() == 1 && want[0] == ".") {
        bool text = false;
        for (const auto& h : have) {
            if (is_text(h)) {
                if (!std::exchange(text, true)) r.items.emplace_back("text/plain", "");
            } else if (h.find('/') != h.npos) {  // (X11's TARGETS has names of its own among them)
                r.items.emplace_back(h, "");
            }
        }
    } else {
        std::size_t bytes = 0;
        for (const auto& w : want) {
            const auto it = std::ranges::find_if(have, [&](const std::string& h) { return h == w || (is_text(w) && is_text(h)); });
            if (it == have.end()) continue;
            if (auto data = read_type(t, primary, *it); data && (bytes += data->size()) <= kClipMax) r.items.emplace_back(w, std::move(*data));
        }
    }
    done.send(std::move(r));
}

// ── OSC 5522, to the terminal ─────────────────────────────────────────────

/// The metadata after `type=`: our id, the selection, the program's password.
std::string clip_meta(std::uint32_t id, bool primary, const std::string& pw, const std::string& name) {
    std::string s = ":id=z" + std::to_string(id);
    if (primary) s += ":loc=primary";
    if (!pw.empty() && !name.empty()) s += ":pw=" + toe::term::base64(pw) + ":name=" + toe::term::base64(name);
    return s;
}

/// One field of an OSC 5522 packet's metadata ("": not there).
std::string_view field(std::string_view head, std::string_view key) {
    for (std::size_t i = 0; i <= head.size();) {
        const std::size_t e = std::min(head.find(':', i), head.size());
        const auto f = head.substr(i, e - i);
        if (f.size() > key.size() && f.starts_with(key) && f[key.size()] == '=') return f.substr(key.size() + 1);
        i = e + 1;
    }
    return {};
}

std::string late_key(std::uint32_t id) { return "clip" + std::to_string(id); }

void answer(std::uint32_t id, std::string bytes, Fx& fx) { fx.send(proto::ClipReply{id, std::move(bytes)}); }

/// The answer to an OSC 52 question (text), or to zero's own middle click.
void answer_text(Model& m, std::uint32_t id, std::string text, Fx& fx) {
    if (id == kOwnClip) paste_text(m, text, fx);
    else answer(id, std::move(text), fx);
}

bool put_by_tool(const proto::ClipItem& item, bool primary, Fx& fx) {
    const Tool t = tool_here();
    if (t == Tool::wayland) {
        std::vector<std::string> argv{"wl-copy", "--type", item.mime};
        if (primary) argv.push_back("--primary");
        fx.cmds.emplace_back(Clipboard{item.bytes, std::move(argv)});
    } else if (t == Tool::x11) {
        fx.cmds.emplace_back(Clipboard{item.bytes, {"xclip", "-i", "-selection", primary ? "primary" : "clipboard", "-t", item.mime}});
    } else {
        return false;
    }
    return true;
}

}  // namespace

/// Do keys as these ask for a paste (⌃V, ⇧Insert, the terminal's own paste)?
/// Then the program they go to may read the clipboard, for a moment.
void note_paste_key(Model& m, std::string_view bytes) {
    for (const std::string_view k : {"\x16", "\x1b[118;", "\x1b[86;", "\x1b[27;5;118~", "\x1b[27;6;86~", "\x1b[2;2~", "\x1b[200~"})
        if (bytes.find(k) != bytes.npos) {
            m.paste_key_ms = m.now_ms;
            return;
        }
}

void clip_ask(Model& m, proto::ClipAsk a, Fx& fx) {
    if (m.term_clip) {  // the terminal's to decide, and to answer (or to ask you first)
        const std::string types = a.kitty ? [&] {
            std::string s;
            for (const auto& t : a.mimes) s += (s.empty() ? "" : " ") + t;
            return s;
        }() : std::string("text/plain");
        fx.out += "\x1b]5522;type=read" + clip_meta(a.id, a.primary, a.pw, a.name) + ";" + toe::term::base64(types) + "\x1b\\";
        fx.cmds.push_back(Cmd::after(late_key(a.id), 120s, ClipLate{a.id}));
        m.clip_waits[a.id] = {.kitty = a.kitty, .mimes = std::move(a.mimes), .stored = std::move(a.stored)};
        return;
    }
    const Tool t = tool_here();
    const bool granted = a.id == kOwnClip || (m.paste_key_ms > 0 && m.now_ms - m.paste_key_ms < kPasteGrantMs);
    if (t != Tool::none && granted) {
        fx.cmds.push_back(Cmd::task(&read_tool, a.id, t, a.primary, a.kitty ? a.mimes : std::vector<std::string>{"text/plain"}));
        m.clip_waits[a.id] = {.kitty = a.kitty, .mimes = std::move(a.mimes), .stored = std::move(a.stored)};
        return;
    }
    if (a.kitty) return answer(a.id, toe::term::osc5522_status("read", "EPERM"), fx);
    if (m.osc52_silent) return answer_text(m, a.id, std::move(a.stored), fx);
    // (a terminal that lets no program read says nothing: what the program
    // put there itself, then, a moment later)
    fx.out += a.primary ? "\x1b]52;p;?\x1b\\" : "\x1b]52;c;?\x1b\\";
    fx.cmds.push_back(Cmd::after(late_key(a.id), 1s, ClipLate{a.id}));
    m.clip52.push_back(a.id);
    m.clip_waits[a.id] = {.kitty = a.kitty, .mimes = std::move(a.mimes), .stored = std::move(a.stored)};
}

void clip_put(Model& m, const proto::ClipPut& p, Fx& fx) {
    const auto text = std::ranges::find_if(p.items, [](const auto& i) { return is_text(i.mime); });
    if (p.id == 0) {  // OSC 52: as the program would have said it here
        if (text == p.items.end()) return;
        fx.out += osc52(text->bytes, p.primary);
        if (!p.primary) fx.cmds.emplace_back(Clipboard{text->bytes, copy_argv(false)});
        return;
    }
    if (m.term_clip) {
        const std::string id = ":id=z" + std::to_string(p.id);
        const auto packet = [&](std::string head, std::string_view data) {
            fx.out += "\x1b]5522;" + std::move(head) + id + (data.empty() ? std::string{} : ";" + toe::term::base64(data)) + "\x1b\\";
        };
        fx.out += "\x1b]5522;type=write" + clip_meta(p.id, p.primary, p.pw, p.name) + "\x1b\\";
        for (const auto& i : p.items) {
            const std::string head = "type=wdata:mime=" + toe::term::base64(i.mime);
            for (std::size_t at = 0; at < i.bytes.size(); at += 4095) packet(head, std::string_view(i.bytes).substr(at, 4095));
        }
        for (const auto& al : p.aliases) packet("type=walias:mime=" + toe::term::base64(al.bytes), al.mime);
        packet("type=wdata", {});
        m.clip_waits[p.id] = {.kitty = true, .write = true};
        fx.cmds.push_back(Cmd::after(late_key(p.id), 120s, ClipLate{p.id}));
        return;
    }
    // one type is what the tools here take: a picture, a file -- else the text
    const auto other = std::ranges::find_if(p.items, [](const auto& i) { return !is_text(i.mime); });
    bool done = false;
    if (other != p.items.end() && (text == p.items.end() || other->mime.starts_with("image/"))) done = put_by_tool(*other, p.primary, fx);
    if (!done && text != p.items.end()) {
        fx.out += osc52(text->bytes, p.primary);
        if (!p.primary) fx.cmds.emplace_back(Clipboard{text->bytes, copy_argv(false)});
        done = true;
    }
    answer(p.id, toe::term::osc5522_status("write", done || p.items.empty() ? "DONE" : "ENOSYS"), fx);
}

/// The terminal answered (`r`: one whole OSC). True: it was the clipboard's.
bool clip_reply(Model& m, std::string_view r, Fx& fx) {
    if (r.starts_with("\x1b]52;")) {
        if (m.clip52.empty()) return true;  // (too late: it isn't typing either)
        const std::uint32_t id = m.clip52.front();
        m.clip52.erase(m.clip52.begin());
        m.osc52_silent = false;
        const auto semi = r.find(';', 5);
        std::string_view body = semi == r.npos ? std::string_view{} : r.substr(semi + 1);
        body = body.substr(0, body.find_first_of("\a\x1b"));
        std::string text;
        (void)toe::term::decode_base64_strict(body, text);
        m.clip_waits.erase(id);
        fx.cmds.push_back(Cmd::cancel(late_key(id)));
        answer_text(m, id, std::move(text), fx);
        return true;
    }
    if (!r.starts_with("\x1b]5522;")) return false;
    std::string_view body = r.substr(7);
    body = body.substr(0, body.find_first_of("\a\x1b"));
    const auto semi = body.find(';');
    const auto head = body.substr(0, semi);
    const auto status = field(head, "status");
    std::string_view id = field(head, "id");
    if (id.empty()) {  // no question's: a paste, told to the program that asked to hear of them
        if (!m.open && !m.history) answer(0, std::string(r), fx);
        return true;
    }
    std::uint32_t n = 0;
    if (id[0] != 'z') return true;
    id.remove_prefix(1);
    (void)std::from_chars(id.data(), id.data() + id.size(), n);
    const auto it = m.clip_waits.find(n);
    if (it == m.clip_waits.end()) return true;
    const bool more = status == "OK" || status == "DATA";
    if (it->second.kitty) {
        answer(n, std::string(r), fx);
    } else {
        std::string part;
        if (status == "DATA" && semi != body.npos && toe::term::decode_base64_strict(body.substr(semi + 1), part) &&
            it->second.text.size() + part.size() <= kClipMax)
            it->second.text += part;
        if (!more) answer_text(m, n, status == "DONE" ? std::move(it->second.text) : std::move(it->second.stored), fx);
    }
    if (!more) {
        m.clip_waits.erase(n);
        fx.cmds.push_back(Cmd::cancel(late_key(n)));
    }
    return true;
}

/// How long an OSC at s[0] may be: a clipboard's text comes in one.
bool clip_reply_open(const Model& m, std::string_view s) {
    return !m.clip52.empty() && s.starts_with("\x1b]52;") && s.size() < kClipMax * 4 / 3 && s.find('\a') == s.npos &&
           (s.find('\x1b', 1) == s.npos || s.find('\x1b', 1) + 1 == s.size());
}

/// Middle click: the primary selection, as everywhere on this desktop -- what
/// zero copied last, while that is it (nothing selected elsewhere since: you
/// haven't left this terminal), or where there is no such thing.
void middle_paste(Model& m, Fx& fx) {
    const Tool t = tool_here();
    if ((!m.clip.empty() && m.clip_here) || (t != Tool::wayland && t != Tool::x11)) return paste_text(m, m.clip, fx);
    fx.cmds.push_back(Cmd::task(&read_tool, kOwnClip, t, true, std::vector<std::string>{"text/plain"}));
    m.clip_waits[kOwnClip] = {.stored = m.clip};
}

/// The command that puts text on this machine's clipboard where the terminal
/// won't by OSC 52 (VTE's -- GNOME Terminal and its kin -- and older
/// Konsoles). Empty: the usual (Client's own, by OS).
std::vector<std::string> copy_argv(bool primary) {
    if (!env_or_null("VTE_VERSION") && !env_or_null("KONSOLE_VERSION")) return {};
    const Tool t = tool_here();
    if (t == Tool::wayland) return primary ? std::vector<std::string>{"wl-copy", "--primary"} : std::vector<std::string>{"wl-copy"};
    if (t == Tool::x11) return {"xclip", "-i", "-selection", primary ? "primary" : "clipboard"};
    return {};
}

}  // namespace zero::client::detail

namespace zero::client {

using namespace detail;

/// The desktop's tool has read the clipboard.
Cmd Client::update(Model& m, ClipRead r) {
    const auto it = m.clip_waits.find(r.id);
    if (it == m.clip_waits.end()) return Cmd::none();
    const auto a = std::move(it->second);
    m.clip_waits.erase(it);
    Fx fx;
    if (!a.kitty) {
        answer_text(m, r.id, r.items.empty() ? a.stored : std::move(r.items.front().second), fx);
    } else if (a.mimes.size() == 1 && a.mimes[0] == ".") {
        std::vector<std::string> types;
        for (auto& [t, _] : r.items) types.push_back(std::move(t));
        fx.send(proto::ClipReply{r.id, toe::term::osc5522_list_reply(types)});
    } else if (r.items.empty()) {
        fx.send(proto::ClipReply{r.id, toe::term::osc5522_status("read", "ENOSYS")});
    } else {
        // (one packet a message: the server gives each the program's own id)
        const std::string all = toe::term::osc5522_read_reply(r.items);
        for (std::size_t i = 0; i < all.size();) {
            const std::size_t e = std::min(all.find("\x1b\\", i), all.size() - 2) + 2;
            fx.send(proto::ClipReply{r.id, all.substr(i, e - i)});
            i = e;
        }
    }
    return fx.done(m);
}

/// The terminal never said.
Cmd Client::update(Model& m, ClipLate l) {
    const auto it = m.clip_waits.find(l.id);
    if (it == m.clip_waits.end()) return Cmd::none();
    auto a = std::move(it->second);
    m.clip_waits.erase(it);
    Fx fx;
    if (std::erase(m.clip52, l.id) > 0) m.osc52_silent = true;  // (it lets no one read: not asked again)
    if (a.kitty) fx.send(proto::ClipReply{l.id, toe::term::osc5522_status(a.write ? "write" : "read", "EPERM")});
    else answer_text(m, l.id, std::move(a.stored), fx);
    return fx.done(m);
}

}  // namespace zero::client
