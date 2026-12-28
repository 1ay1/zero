// Shell integration: the hooks zero adds to the bash, zsh and fish it starts,
// so a tab can say what runs in it and how it went (✓ make, ✗ pytest) with no
// setup -- the way Ghostty and kitty do it for the shells they start -- and so
// a shell knows where you sit now: a tab opened over ssh and come back to at
// the desk has the desk's display (session_env.cpp). Your dotfiles are never
// touched: bash gets two environment variables, zsh a ZDOTDIR that hands
// straight back to yours, fish a command to run after its config (-C). fish
// (4+) says how its commands went itself.
// The marks are OSC 133 (A prompt, C command starts, D;status it ended) and
// OSC 7 (the folder): a shell that already sends them sends them twice, which
// is harmless. ZERO_NO_SHELL_INTEGRATION=1 turns it off.

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string_view>
#include <system_error>

#include <maya/runtime.hpp>

#include "zero/sys/sys.hpp"

namespace zero::sys {

namespace {
std::string hooks_dir() { return join(join(state_dir(), "shell"), "zsh"); }
std::string bash_rc() { return join(join(join(state_dir(), "shell"), "bash"), "rc"); }
std::string fish_rc() { return join(join(join(state_dir(), "shell"), "fish"), "zero.fish"); }

// What each hook does about where you sit ($ZERO_SESSION, the file; its lines
// call __zero_env NAME ['value']). $ZERO_SESSION_BASE, the same lines, is what
// the shell was started with: remembered first. Later a variable is changed
// only while it still is what zero said last -- one you or your config set is
// yours. Looking costs a read of one short line before a command.

// bash, started as `bash --posix` with ENV pointing here (an interactive
// shell in POSIX mode reads $ENV, and nothing else, first): this leaves POSIX
// mode, reads your startup files exactly as bash would -- as a login shell, or
// not -- and only THEN adds the hooks, so a .bashrc that sets PROMPT_COMMAND
// outright (starship, oh-my-bash) can't drop them. The hooks run first at each
// prompt and hand the command's status on, untouched.
// (What starting in POSIX mode leaves behind is put back first: a history file
// of its own, ~/.sh_history, inherit_errexit, and $ENV -- yours, if you have one.)
constexpr std::string_view kBashRc = R"BASH(# zero's shell integration (written by zero)
builtin set +o posix
builtin shopt -u inherit_errexit 2>/dev/null
if [[ -n "${ZERO_ENV+x}" ]]; then ENV="$ZERO_ENV"; builtin unset ZERO_ENV; else builtin unset ENV; fi
[[ "$HISTFILE" == ~/.sh_history ]] && HISTFILE=~/.bash_history
if [[ -n "${ZERO_SESSION-}" ]]; then
  __zero_env() {
    builtin local was="__zero_was_$1"
    if [[ -n "${__zero_first-}" ]]; then builtin printf -v "$was" %s "${2-}"; builtin return; fi
    [[ "${!1-}" == "${!was-}" ]] || builtin return 0
    builtin printf -v "$was" %s "${2-}"
    if (( $# > 1 )); then builtin export "$1=$2"; else builtin unset "$1"; fi
  }
  __zero_session() {
    builtin local id=
    { IFS= builtin read -r id < "$ZERO_SESSION"; } 2>/dev/null
    [[ -z "$id" || "$id" == "${__zero_id-}" ]] && builtin return 0
    __zero_id=$id
    builtin source "$ZERO_SESSION"
  }
  __zero_first=1
  builtin eval "${ZERO_SESSION_BASE-}"
  builtin unset ZERO_SESSION_BASE __zero_first
else
  __zero_session() { :; }
fi
if builtin shopt -q login_shell; then
  [[ -r /etc/profile ]] && builtin source /etc/profile
  for __zero_f in ~/.bash_profile ~/.bash_login ~/.profile; do
    if [[ -r "$__zero_f" ]]; then builtin source "$__zero_f"; break; fi
  done
else
  [[ -r /etc/bash.bashrc ]] && builtin source /etc/bash.bashrc
  [[ -r ~/.bashrc ]] && builtin source ~/.bashrc
fi
builtin unset __zero_f
__zero_prompt() {
  local s=$? p=${PWD//\%/%25}
  p=${p//[[:cntrl:]]/?}  # (a folder's name is data: never an escape that ends this one early)
  builtin printf '\e]133;D;%s\a\e]7;file://%s%s\a\e]133;A\a' "$s" "$HOSTNAME" "$p"
  __zero_session
  return $s
}
if [[ "$(builtin declare -p PROMPT_COMMAND 2>/dev/null)" == "declare -a"* ]]; then
  PROMPT_COMMAND=(__zero_prompt "${PROMPT_COMMAND[@]}")
else
  PROMPT_COMMAND="__zero_prompt${PROMPT_COMMAND:+; $PROMPT_COMMAND}"
fi
PS0="${PS0}"$'\e]133;C\a'
# before a command, too: you may have come back while the prompt stood there
# (5.3's ${ ...; } runs in this shell; an older bash hears at the next prompt)
(( BASH_VERSINFO[0] > 5 || (BASH_VERSINFO[0] == 5 && BASH_VERSINFO[1] >= 3) )) && PS0='${ __zero_session; }'"$PS0"
)BASH";

/// The shell `argv` starts (its login shell when empty), if it's only the
/// shell -- `bash -l`, `/usr/bin/zsh` -- and not a command run in one.
std::string plain_shell(const std::vector<std::string>& argv) {
    if (argv.empty()) return maya::platform::default_shell();
    if (argv.size() > 2) return {};
    if (argv.size() == 2 && argv[1] != "-l" && argv[1] != "--login" && argv[1] != "-i") return {};
    return argv[0];
}

// zsh reads $ZDOTDIR/.zshenv first: this one puts your ZDOTDIR back, reads
// your .zshenv, and adds the hooks -- then zsh goes on to your .zprofile,
// .zshrc and .zlogin as always (from your ZDOTDIR, restored).
constexpr std::string_view kZshEnv = R"ZSH(# zero's shell integration (written by zero; see zero's docs: Settings > Tabs)
if [[ -n "${ZERO_ZDOTDIR+x}" ]]; then ZDOTDIR="$ZERO_ZDOTDIR"; else unset ZDOTDIR; fi
unset ZERO_ZDOTDIR
if [[ -n "${ZERO_SESSION-}" ]]; then
  __zero_env() {
    emulate -L zsh
    local was="__zero_was_$1"
    if [[ -n "${__zero_first-}" ]]; then typeset -g "$was=${2-}"; return; fi
    [[ "${(P)1-}" == "${(P)was-}" ]] || return 0
    typeset -g "$was=${2-}"
    if (( $# > 1 )); then export "$1=$2"; else unset "$1"; fi
  }
  __zero_session() {
    emulate -L zsh
    local id=
    { IFS= read -r id < "$ZERO_SESSION" } 2>/dev/null
    [[ -z "$id" || "$id" == "${__zero_id-}" ]] && return 0
    typeset -g __zero_id=$id
    source "$ZERO_SESSION"
  }
  __zero_first=1
  eval "${ZERO_SESSION_BASE-}"
  unset ZERO_SESSION_BASE __zero_first
else
  __zero_session() { : }
fi
[[ -r "${ZDOTDIR:-$HOME}/.zshenv" ]] && source "${ZDOTDIR:-$HOME}/.zshenv"
if [[ -o interactive ]]; then
  autoload -Uz add-zsh-hook
  __zero_precmd() {
    local s=$? p=${PWD//\%/%25}
    p=${p//[[:cntrl:]]/?}  # (a folder's name is data: never an escape that ends this one early)
    builtin printf '\e]133;D;%s\a\e]7;file://%s%s\a\e]133;A\a' "$s" "$HOST" "$p"
    __zero_session
    return $s
  }
  __zero_preexec() { print -n "\e]133;C\a"; __zero_session }
  add-zsh-hook precmd __zero_precmd
  add-zsh-hook preexec __zero_preexec
fi
)ZSH";

// fish: read after its config. (`$name` twice is the variable it names.)
constexpr std::string_view kFishRc = R"FISH(# zero's shell integration (written by zero)
if set -q ZERO_SESSION
    function __zero_env
        set -l name $argv[1]
        set -l was __zero_was_$name
        if set -q __zero_first
            set -g $was "$argv[2]"
            return
        end
        test "$$name" = "$$was"; or return 0
        set -g $was "$argv[2]"
        if set -q argv[2]
            set -gx $name $argv[2]
        else
            set -eg $name
        end
    end
    function __zero_session --on-event fish_prompt --on-event fish_preexec
        test -r "$ZERO_SESSION"; or return 0
        read -l id <"$ZERO_SESSION"
        test -z "$id" -o "$id" = "$__zero_id"; and return 0
        set -g __zero_id $id
        source "$ZERO_SESSION"
    end
    set -g __zero_first 1
    eval "$ZERO_SESSION_BASE"
    set -e __zero_first
    set -e ZERO_SESSION_BASE
end
)FISH";
}  // namespace

void write_shell_hooks() {
    if (std::getenv("ZERO_NO_SHELL_INTEGRATION")) return;
    // (only when changed: a shell reading one mid-write must never see half)
    const auto put = [](const std::string& path, std::string_view text) {
        if (read_file(path) != text) (void)write_private(path, std::string(text));
    };
    put(join(hooks_dir(), ".zshenv"), kZshEnv);
    put(bash_rc(), kBashRc);
    put(fish_rc(), kFishRc);
}

void add_shell_hooks(SpawnSpec& spec) {
    if (std::getenv("ZERO_NO_SHELL_INTEGRATION") ||
        std::ranges::any_of(spec.base, [](const std::string& kv) { return kv.starts_with("ZERO_NO_SHELL_INTEGRATION="); }))
        return;
    auto& argv = spec.argv;
    auto& env = spec.env;
    // (what its terminal has set, not the server: a shell starts from that)
    const auto had = [&](std::string_view name) -> std::optional<std::string> {
        for (const auto& kv : spec.base)
            if (kv.size() > name.size() && kv[name.size()] == '=' && kv.starts_with(name)) return kv.substr(name.size() + 1);
        if (!spec.base.empty()) return std::nullopt;
        const char* v = std::getenv(std::string(name).c_str());
        return v ? std::optional<std::string>(v) : std::nullopt;
    };
    const std::string sh = plain_shell(argv);
    const std::string name = std::filesystem::path(sh).filename().string();
    std::error_code ec;
    if (name == "bash") {
        if (!std::filesystem::exists(bash_rc(), ec)) return;  // (without it: bash as it was)
#if defined(__APPLE__)
        // macOS's own bash is 3.2: started this way it skips your startup
        // files, and it has no PS0 to mark a command's start anyway -- left
        // exactly as it was. (A newer bash, from Homebrew, gets the hooks.)
        if (std::filesystem::equivalent(sh, "/bin/bash", ec)) return;
#endif
        const bool login = argv.size() != 2 || argv[1] != "-i";  // (zero starts login shells)
        argv = {sh, "--posix", login ? "-l" : "-i"};
        if (const auto e = had("ENV")) env.push_back("ZERO_ENV=" + *e);
        env.push_back("ENV=" + bash_rc());
    } else if (name == "zsh") {
        // (only with the file there: a ZDOTDIR without it would skip your .zshrc)
        if (!std::filesystem::exists(join(hooks_dir(), ".zshenv"), ec)) return;
        if (const auto z = had("ZDOTDIR")) env.push_back("ZERO_ZDOTDIR=" + *z);
        env.push_back("ZDOTDIR=" + hooks_dir());
    } else if (name == "fish") {
        const std::string rc = fish_rc();
        if (rc.find_first_of("'\\") != rc.npos || !std::filesystem::exists(rc, ec)) return;
        const bool login = argv.size() != 2 || argv[1] != "-i";
        argv = {sh, login ? "-l" : "-i", "-C", "source '" + rc + "'"};
    }
}

}  // namespace zero::sys
