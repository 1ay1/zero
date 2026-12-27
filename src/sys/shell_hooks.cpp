// Shell integration: the hooks zero adds to the bash and zsh it starts, so a
// tab can say what runs in it and how it went (✓ make, ✗ pytest) with no
// setup -- the way Ghostty and kitty do it for the shells they start. Your
// dotfiles are never touched: bash gets two environment variables, zsh a
// ZDOTDIR that hands straight back to yours. fish (4+) says it all itself.
// The marks are OSC 133 (A prompt, C command starts, D;status it ended) and
// OSC 7 (the folder): a shell that already sends them sends them twice, which
// is harmless. ZERO_NO_SHELL_INTEGRATION=1 turns it off.

#include <cstdlib>
#include <filesystem>
#include <system_error>

#include <maya/runtime.hpp>

#include "zero/sys/sys.hpp"

namespace zero::sys {

namespace {
std::string hooks_dir() { return join(join(state_dir(), "shell"), "zsh"); }
std::string bash_rc() { return join(join(join(state_dir(), "shell"), "bash"), "rc"); }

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
  return $s
}
if [[ "$(builtin declare -p PROMPT_COMMAND 2>/dev/null)" == "declare -a"* ]]; then
  PROMPT_COMMAND=(__zero_prompt "${PROMPT_COMMAND[@]}")
else
  PROMPT_COMMAND="__zero_prompt${PROMPT_COMMAND:+; $PROMPT_COMMAND}"
fi
PS0="${PS0}"$'\e]133;C\a'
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
[[ -r "${ZDOTDIR:-$HOME}/.zshenv" ]] && source "${ZDOTDIR:-$HOME}/.zshenv"
if [[ -o interactive ]]; then
  autoload -Uz add-zsh-hook
  __zero_precmd() {
    local s=$? p=${PWD//\%/%25}
    p=${p//[[:cntrl:]]/?}  # (a folder's name is data: never an escape that ends this one early)
    builtin printf '\e]133;D;%s\a\e]7;file://%s%s\a\e]133;A\a' "$s" "$HOST" "$p"
    return $s
  }
  __zero_preexec() { print -n "\e]133;C\a" }
  add-zsh-hook precmd __zero_precmd
  add-zsh-hook preexec __zero_preexec
fi
)ZSH";
}  // namespace

void write_shell_hooks() {
    if (std::getenv("ZERO_NO_SHELL_INTEGRATION")) return;
    // (only when changed: a shell reading one mid-write must never see half)
    const auto put = [](const std::string& path, std::string_view text) {
        if (read_file(path) != text) (void)write_private(path, std::string(text));
    };
    put(join(hooks_dir(), ".zshenv"), kZshEnv);
    put(bash_rc(), kBashRc);
}

void add_shell_hooks(std::vector<std::string>& argv, std::vector<std::string>& env) {
    if (std::getenv("ZERO_NO_SHELL_INTEGRATION")) return;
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
        if (const char* e = std::getenv("ENV")) env.push_back(std::string("ZERO_ENV=") + e);
        env.push_back("ENV=" + bash_rc());
    } else if (name == "zsh") {
        // (only with the file there: a ZDOTDIR without it would skip your .zshrc)
        if (!std::filesystem::exists(join(hooks_dir(), ".zshenv"), ec)) return;
        if (const char* z = std::getenv("ZDOTDIR")) env.push_back(std::string("ZERO_ZDOTDIR=") + z);
        env.push_back("ZDOTDIR=" + hooks_dir());
    }
}

}  // namespace zero::sys
