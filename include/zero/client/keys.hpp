#pragma once
// Keys: decoding terminal input, and zero's own key bindings.
//
// Input can arrive in two encodings at once: legacy bytes (Ctrl+B is 0x02)
// and, when the program inside enabled the kitty keyboard protocol, CSI u
// (Ctrl+B is ESC [ 98 ; 5 u). The prefix detector understands both, or the
// prefix key would stop working the moment you open an editor that asks for
// the better protocol.
//
// Bindings are an enum whose enumerators carry their key and help text as
// annotations. The dispatch table, the help screen and the "unbound key"
// message are all generated from that one declaration.

#include <cstdint>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zero::keys {

/// A character a key can type: a Unicode scalar value that isn't a control
/// (not a surrogate, nothing past U+10FFFF, no C1 -- which a name must not hold).
constexpr bool typable(unsigned long cp) { return cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF) && !(cp >= 0x7f && cp <= 0x9f); }


// ── decoded keys ──────────────────────────────────────────────────────────

enum class Special : std::uint8_t { none, up, down, left, right, home, end, page_up, page_down, del, enter, tab, backtab, backspace, escape };

struct Key {
    char32_t cp = 0;               // a character, when !special
    Special special = Special::none;
    bool ctrl = false, alt = false, shift = false;
    constexpr bool operator==(const Key&) const = default;
};

/// Split raw input into keys. Bytes that aren't a complete key yet (a lone
/// ESC at the end may be the start of a sequence) are left in `rest`.
/// `final_flush` treats a trailing lone ESC as the Escape key.
std::vector<Key> decode(std::string_view in, std::string& rest, bool final_flush);

/// Does `in` start with the prefix key (`ctrl`+`letter`) in either encoding?
/// Returns its length in bytes, 0 if not.
std::size_t match_prefix(std::string_view in, char letter);

/// The bytes a terminal sends for ctrl+letter, legacy encoding.
inline std::string prefix_bytes(char letter) { return std::string(1, static_cast<char>(letter & 0x1f)); }

// ── bindings ──────────────────────────────────────────────────────────────

struct bind {
    const char* keys;  // the key(s) after the prefix, as typed: "d", "s", "?"
    const char* help;
    consteval bind(const char* k, const char* h)
        : keys(std::define_static_string(std::string_view(k))), help(std::define_static_string(std::string_view(h))) {}
};

enum class Action : std::uint8_t {
    switcher  [[= bind("s", "windows: the map -- every window, tab and frame, previewed")]],
    find      [[= bind("/ f", "find: any window, tab, action or setting")]],
    detach    [[= bind("d", "detach: the window keeps running")]],
    create    [[= bind("c t", "new tab (here, or home: ✦)")]],
    next      [[= bind("n )", "next tab")]],
    previous  [[= bind("p (", "previous tab")]],
    last      [[= bind("l", "last tab you were in")]],
    rename    [[= bind(",", "rename this tab")]],
    move_left  [[= bind("<", "move this tab left (as dragging it does)")]],
    move_right [[= bind(">", "move this tab right")]],
    kill      [[= bind("x", "close this frame (its shell ends; asks if busy). The last frame closes the tab")]],
    split_right [[= bind("| %", "split right: a new frame beside this one, a new shell in the same folder")]],
    split_down  [[= bind("- \"", "split below: a new frame under this one, a new shell in the same folder")]],
    zoom_frame  [[= bind("z", "zoom: this frame fills the tab (again: back)")]],
    pick_frame  [[= bind("w", "go to frame: each shows a key label (1–9, then a–z); press it")]],
    history   [[= bind("h", "search this tab's history: every match lit, n/N")]],
    settings  [[= bind("o", "settings: colours, prefix, bar, mouse, …")]],
    redraw    [[= bind("r", "redraw the screen")]],
    help      [[= bind("?", "help: keys and mouse")]],
};

/// The action bound to a key typed after the prefix.
constexpr std::optional<Action> lookup(char32_t cp) {
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^Action))) {
        constexpr bind b = std::meta::extract<bind>(std::meta::annotations_of_with_type(e, ^^bind)[0]);
        for (const char* k = b.keys; *k; ++k)
            if (*k != ' ' && static_cast<char32_t>(*k) == cp) return [:e:];
    }
    return std::nullopt;
}

struct BindingInfo {
    std::string_view keys, help, name;
};

/// Every binding, in declaration order, for the help screen.
inline std::vector<BindingInfo> bindings() {
    std::vector<BindingInfo> out;
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^Action))) {
        constexpr bind b = std::meta::extract<bind>(std::meta::annotations_of_with_type(e, ^^bind)[0]);
        out.push_back({b.keys, b.help, std::meta::identifier_of(e)});
    }
    return out;
}

static_assert(lookup(U'd') == Action::detach);
static_assert(lookup(U')') == Action::next);
static_assert(!lookup(U'Z'));

}  // namespace zero::keys
