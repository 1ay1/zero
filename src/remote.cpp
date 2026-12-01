// `zero ssh host [session]`.
//
// Because zero streams a program's bytes to your terminal untouched, running
// it over ssh is already native: `ssh -t host zero` just works, scrollback and
// all. This command adds the conveniences: it finds zero on the remote host,
// copies this binary there (~/.local/bin/zero) when it's missing, and
// re-attaches. Run it again after a dropped connection and you're back where
// you were.

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "zero/oneshot.hpp"
#include "zero/sys/sys.hpp"

namespace zero::remote {

namespace {

std::string quote(const std::string& s) {
    std::string q = "'";
    for (char c : s) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return q + "'";
}

/// Run ssh with args; stdin from `in_fd` (-1 = /dev/null). Returns exit status.
int run_ssh(const std::vector<std::string>& args, int in_fd, std::string* out) {
    int pipefd[2] = {-1, -1};
    if (out && ::pipe(pipefd) != 0) return -1;
    const pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        const int in = in_fd >= 0 ? in_fd : ::open("/dev/null", O_RDONLY);
        ::dup2(in, 0);
        if (out) {
            ::dup2(pipefd[1], 1);
            ::close(pipefd[0]);
        }
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>("ssh"));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execvp("ssh", argv.data());
        ::_exit(127);
    }
    if (out) {
        ::close(pipefd[1]);
        char buf[4096];
        ssize_t n;
        while ((n = ::read(pipefd[0], buf, sizeof buf)) > 0) out->append(buf, static_cast<std::size_t>(n));
        ::close(pipefd[0]);
    }
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : 255;
}

}  // namespace

int ssh(const std::string& host, const std::string& name, const std::string& prefix, bool install) {
    if (host.empty()) {
        std::fprintf(stderr, "zero: usage: zero ssh [user@]host [session]\n");
        return 1;
    }
    // Reuse one connection for the probe, the copy and the session.
    const std::string ctl = "-oControlPath=/tmp/zero-ssh-%C";
    const std::vector<std::string> mux = {"-oControlMaster=auto", ctl, "-oControlPersist=60"};

    // 1. where is zero over there?
    std::string where;
    auto probe = mux;
    probe.insert(probe.end(), {host, "command -v zero 2>/dev/null || { test -x ~/.local/bin/zero && echo ~/.local/bin/zero; }"});
    if (run_ssh(probe, -1, &where) == 255) {
        std::fprintf(stderr, "zero: couldn't reach %s\n", host.c_str());
        return 1;
    }
    while (!where.empty() && (where.back() == '\n' || where.back() == '\r')) where.pop_back();

    // 2. not there: copy ourselves over
    if (where.empty()) {
        if (!install) {
            std::fprintf(stderr, "zero: %s has no zero; drop --no-install to copy this one over\n", host.c_str());
            return 1;
        }
        std::fprintf(stderr, "\x1b[2m[zero]\x1b[0m installing zero on %s → ~/.local/bin/zero\n", host.c_str());
        const int self = ::open(sys::self_exe().c_str(), O_RDONLY);
        if (self < 0) return std::fprintf(stderr, "zero: can't read my own binary\n"), 1;
        auto copy = mux;
        copy.insert(copy.end(), {host, "mkdir -p ~/.local/bin && cat > ~/.local/bin/zero.tmp && chmod +x ~/.local/bin/zero.tmp && "
                                       "mv ~/.local/bin/zero.tmp ~/.local/bin/zero && ~/.local/bin/zero version >/dev/null"});
        const int rc = run_ssh(copy, self, nullptr);
        ::close(self);
        if (rc != 0) {
            std::fprintf(stderr, "zero: install failed (is the remote the same OS/arch? build with -DZERO_STATIC=ON)\n");
            return 1;
        }
        where = "~/.local/bin/zero";
    }

    // 3. attach, with the remote end owning the session
    std::string cmd = (where.starts_with("~") ? where : quote(where)) + " attach";
    if (!name.empty()) cmd += " " + quote(name);
    if (!prefix.empty()) cmd += " --prefix " + quote(prefix);
    std::vector<std::string> args = mux;
    args.insert(args.end(), {"-t", host, cmd});
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>("ssh"));
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    ::execvp("ssh", argv.data());
    std::perror("zero: exec ssh");
    return 1;
}

}  // namespace zero::remote
