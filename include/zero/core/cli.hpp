#pragma once
// zero::cli — a command line DERIVED from types, by reflection.
//
// A subcommand is a struct; its fields are its options:
//
//   struct [[=doc("open a window")]] [[=alias("a")]] attach {
//       [[=doc("window name"), =positional{}]] std::string name;
//       [[=doc("don't create it"), =flag('x')]]  bool no_create = false;
//   };
//   using Command = std::variant<attach, ls, ...>;
//
//   auto cmd = cli::parse<Command>(argc, argv);   // std::expected<Command, std::string>
//   cli::help<Command>("zero");                    // generated, never stale
//
// The command name is the struct's identifier with '_' as '-'; a field
// `history_lines` is `--history-lines`. Booleans are switches (`--x` /
// `--no-x`); strings and integers take a value (`--x v` or `--x=v`); fields
// marked `positional` are filled in order from the bare arguments, and a
// `std::vector<std::string>` positional takes the rest (everything after
// `--` too). An unsupported field type is a compile error, not a runtime
// surprise.

#include <charconv>
#include <concepts>
#include <cstdint>
#include <expected>
#include <meta>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace zero::cli {

// ── annotations ───────────────────────────────────────────────────────────

struct doc {
    const char* text;
    consteval doc(const char* t) : text(std::define_static_string(std::string_view(t))) {}
};
struct alias {
    const char* name;
    consteval alias(const char* n) : name(std::define_static_string(std::string_view(n))) {}
};
struct flag {
    char short_name;
    consteval flag(char c) : short_name(c) {}
};
struct positional {};

// ── reflection helpers ────────────────────────────────────────────────────

namespace detail {

consteval auto fields(std::meta::info t) {
    return std::meta::nonstatic_data_members_of(t, std::meta::access_context::unchecked());
}

template <class A>
consteval bool has_annotation(std::meta::info r) {
    return !std::meta::annotations_of_with_type(r, ^^A).empty();
}

template <class A>
consteval A annotation(std::meta::info r) {
    return std::meta::extract<A>(std::meta::annotations_of_with_type(r, ^^A)[0]);
}

consteval const char* doc_of(std::meta::info r) {
    return has_annotation<doc>(r) ? annotation<doc>(r).text : "";
}

/// identifier with '_' → '-', as a static string usable at runtime.
consteval const char* kebab(std::meta::info r) {
    std::string s{std::meta::identifier_of(r)};
    while (!s.empty() && s.back() == '_') s.pop_back();  // `new_` → "new"
    for (char& c : s)
        if (c == '_') c = '-';
    return std::define_static_string(s);
}

template <class T> inline constexpr bool is_strvec = false;
template <> inline constexpr bool is_strvec<std::vector<std::string>> = true;

template <class T>
concept Value = std::same_as<T, std::string> || (std::integral<T> && !std::same_as<T, bool>);

template <class T>
concept Field = Value<T> || std::same_as<T, bool> || is_strvec<T>;

template <class T>
consteval bool all_fields_supported() {
    bool ok = true;
    template for (constexpr auto m : std::define_static_array(fields(^^T))) {
        ok = ok && Field<typename[:std::meta::type_of(m):]>;
    }
    return ok;
}

template <Value T>
std::expected<void, std::string> assign(T& out, std::string_view v, std::string_view name) {
    if constexpr (std::same_as<T, std::string>) {
        out.assign(v);
    } else {
        auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
        if (ec != std::errc{} || p != v.data() + v.size())
            return std::unexpected("--" + std::string(name) + ": not a number: '" + std::string(v) + "'");
    }
    return {};
}

template <class C>
std::expected<C, std::string> parse_into(std::vector<std::string_view> args) {
    static_assert(all_fields_supported<C>(),
                  "zero::cli: a command field has a type the CLI can't parse "
                  "(use bool, an integer, std::string, or std::vector<std::string>)");
    C cmd{};
    std::vector<std::string_view> bare;
    bool rest = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (rest || a.size() < 2 || a[0] != '-') { bare.push_back(a); continue; }
        if (a == "--") { rest = true; continue; }

        std::string_view key, val;
        bool has_val = false;
        bool negated = false;
        if (a.starts_with("--")) {
            key = a.substr(2);
            if (auto eq = key.find('='); eq != key.npos) {
                val = key.substr(eq + 1);
                key = key.substr(0, eq);
                has_val = true;
            }
        } else {
            key = a.substr(1, 1);  // short: -x [value] or -xvalue
            if (a.size() > 2) { val = a.substr(2); has_val = true; }
        }

        bool matched = false;
        std::expected<void, std::string> err{};
        template for (constexpr auto m : std::define_static_array(fields(^^C))) {
            using T = typename[:std::meta::type_of(m):];
            constexpr std::string_view long_name = kebab(m);
            constexpr char short_name = has_annotation<flag>(m) ? annotation<flag>(m).short_name : '\0';
            if constexpr (!is_strvec<T>) {
                const bool is_long = a.starts_with("--");
                bool hit = is_long ? key == long_name : (short_name && key.size() == 1 && key[0] == short_name);
                if constexpr (std::same_as<T, bool>) {
                    if (!hit && is_long && key.starts_with("no-") && key.substr(3) == long_name) {
                        hit = true;
                        negated = true;
                    }
                }
                if (hit && !matched) {
                    matched = true;
                    if constexpr (std::same_as<T, bool>) {
                        if (has_val) err = std::unexpected("--" + std::string(long_name) + " takes no value");
                        cmd.[:m:] = !negated;
                    } else {
                        if (!has_val) {
                            if (i + 1 >= args.size()) {
                                err = std::unexpected("--" + std::string(long_name) + " needs a value");
                            } else {
                                val = args[++i];
                            }
                        }
                        if (err) err = assign(cmd.[:m:], val, long_name);
                    }
                }
            }
        }
        if (!err) return std::unexpected(err.error());
        if (!matched) return std::unexpected("unknown option '" + std::string(a) + "'");
    }

    // positional fields, in declaration order
    std::size_t next = 0;
    template for (constexpr auto m : std::define_static_array(fields(^^C))) {
        if constexpr (has_annotation<positional>(m)) {
            using T = typename[:std::meta::type_of(m):];
            if constexpr (is_strvec<T>) {
                while (next < bare.size()) cmd.[:m:].emplace_back(bare[next++]);
            } else if constexpr (Value<T>) {
                if (next < bare.size()) {
                    if (auto ok = assign(cmd.[:m:], bare[next++], kebab(m)); !ok) return std::unexpected(ok.error());
                }
            }
        }
    }
    if (next < bare.size()) return std::unexpected("unexpected argument '" + std::string(bare[next]) + "'");
    return cmd;
}

template <class C>
consteval bool named(std::meta::info, std::string_view) { return false; }

template <class C>
bool matches(std::string_view word) {
    if (word == kebab(^^C)) return true;
    template for (constexpr auto an : std::define_static_array(std::meta::annotations_of_with_type(^^C, ^^alias))) {
        if (word == std::meta::extract<alias>(an).name) return true;
    }
    return false;
}

}  // namespace detail

// ── parse ─────────────────────────────────────────────────────────────────

/// argv → one alternative of the Command variant. With no subcommand (or
/// the first argument is an option), the FIRST alternative is used.
template <class Command>
std::expected<Command, std::string> parse(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    std::expected<Command, std::string> out = std::unexpected(std::string{});
    bool found = false;

    if (!args.empty()) {
        // (a command's alias may be dashed -- `-h`, `--help` -- so look it up
        // too; any other option goes to the first command, below)
        const std::string_view word = args[0];
        [&]<class... C>(std::type_identity<std::variant<C...>>) {
            ((!found && detail::matches<C>(word)
                  ? (found = true,
                     out = detail::parse_into<C>({args.begin() + 1, args.end()})
                               .transform([](C c) { return Command{std::move(c)}; }),
                     0)
                  : 0),
             ...);
        }(std::type_identity<Command>{});
        if (found) return out;
        if (!word.starts_with('-')) return std::unexpected("unknown command '" + std::string(word) + "' (try 'help')");
    }
    using First = std::variant_alternative_t<0, Command>;
    return detail::parse_into<First>(std::move(args)).transform([](First c) { return Command{std::move(c)}; });
}

/// Usage text, generated from the Command variant and its annotations.
template <class Command>
std::string help(std::string_view prog) {
    std::string s;
    auto pad = [](std::string str, std::size_t w) {
        if (str.size() < w) str.append(w - str.size(), ' ');
        return str;
    };
    [&]<class... C>(std::type_identity<std::variant<C...>>) {
        (([&] {
             std::string head = std::string(prog) + " " + detail::kebab(^^C);
             template for (constexpr auto m : std::define_static_array(detail::fields(^^C))) {
                 if constexpr (detail::has_annotation<positional>(m)) {
                     using T = typename[:std::meta::type_of(m):];
                     head += detail::is_strvec<T> ? std::string(" [") + detail::kebab(m) + "...]"
                                                  : std::string(" [") + detail::kebab(m) + "]";
                 }
             }
             std::string names;
             template for (constexpr auto an :
                           std::define_static_array(std::meta::annotations_of_with_type(^^C, ^^alias))) {
                 names += names.empty() ? " (" : ", ";
                 names += std::meta::extract<alias>(an).name;
             }
             if (!names.empty()) names += ")";
             s += "  \x1b[1m" + pad(head, 34) + "\x1b[0m" + detail::doc_of(^^C) + "\x1b[2m" + names + "\x1b[0m\n";
             template for (constexpr auto m : std::define_static_array(detail::fields(^^C))) {
                 if constexpr (!detail::has_annotation<positional>(m)) {
                     using T = typename[:std::meta::type_of(m):];
                     std::string opt = "--" + std::string(detail::kebab(m));
                     if constexpr (detail::has_annotation<flag>(m))
                         opt = std::string("-") + detail::annotation<flag>(m).short_name + ", " + opt;
                     if constexpr (!std::same_as<T, bool>) opt += " <v>";
                     s += "      \x1b[36m" + pad(opt, 30) + "\x1b[0m\x1b[2m" + detail::doc_of(m) + "\x1b[0m\n";
                 }
             }
         }()),
         ...);
    }(std::type_identity<Command>{});
    return s;
}

/// The same, as Markdown (for the manual: `zero reference`). Internal
/// options (their doc starts "(internal)") are left out.
template <class Command>
std::string markdown(std::string_view prog) {
    std::string s;
    [&]<class... C>(std::type_identity<std::variant<C...>>) {
        (([&] {
             std::string head = std::string(prog) + " " + detail::kebab(^^C);
             template for (constexpr auto m : std::define_static_array(detail::fields(^^C))) {
                 if constexpr (detail::has_annotation<positional>(m)) {
                     using T = typename[:std::meta::type_of(m):];
                     head += detail::is_strvec<T> ? std::string(" [") + detail::kebab(m) + "...]" : std::string(" [") + detail::kebab(m) + "]";
                 }
             }
             s += "### `" + head + "`\n\n" + std::string(detail::doc_of(^^C)) + ".";
             std::string names;
             template for (constexpr auto an : std::define_static_array(std::meta::annotations_of_with_type(^^C, ^^alias))) {
                 names += names.empty() ? " Also: " : ", ";
                 names += "`" + std::string(std::meta::extract<alias>(an).name) + "`";
             }
             s += names + "\n\n";
             std::string opts;
             template for (constexpr auto m : std::define_static_array(detail::fields(^^C))) {
                 const std::string_view d = detail::doc_of(m);
                 if (d.starts_with("(internal)")) continue;
                 using T = typename[:std::meta::type_of(m):];
                 std::string name;
                 if constexpr (detail::has_annotation<positional>(m)) {
                     name = "`" + std::string(detail::kebab(m)) + "`";
                 } else {
                     name = "`--" + std::string(detail::kebab(m)) + (std::same_as<T, bool> ? "" : " <v>") + "`";
                     if constexpr (detail::has_annotation<flag>(m)) name = std::string("`-") + detail::annotation<flag>(m).short_name + "`, " + name;
                 }
                 opts += "| " + name + " | " + std::string(d) + " |\n";
             }
             if (!opts.empty()) s += "| argument | |\n|---|---|\n" + opts + "\n";
         }()),
         ...);
    }(std::type_identity<Command>{});
    return s;
}

}  // namespace zero::cli
