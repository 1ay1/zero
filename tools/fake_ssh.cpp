// tools/fake_ssh.cpp — a stand-in for ssh in tests: skips ssh's options and
// the host, then runs the remote command with a POSIX shell on this machine
// ($ZERO_FAKE_SSH_SHELL, default `sh`), stdio inherited. With the file
// $ZERO_FAKE_SSH_DOWN present it fails as an unreachable host does (255).
#include <maya/runtime.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

int main(int argc, char** argv) {
    namespace mp = maya::platform;
    const auto args = mp::utf8_args(argc, argv);
    std::size_t i = 1;
    while (i < args.size() && (args[i] == "-t" || args[i].starts_with("-o"))) ++i;
    if (i < args.size()) ++i;  // the host
    std::string cmd;
    for (; i < args.size(); ++i) cmd += (cmd.empty() ? "" : " ") + args[i];
    if (const char* down = std::getenv("ZERO_FAKE_SSH_DOWN"); down && *down && mp::path_exists(down)) return 255;
    const char* sh = std::getenv("ZERO_FAKE_SSH_SHELL");
    mp::process_spec spec;
    spec.argv = {sh && *sh ? sh : "sh", "-c", cmd};
    spec.stdin_from = spec.stdout_to = spec.stderr_to = mp::stream_to::inherit;
    spec.new_session = false;
    auto p = mp::native_process::spawn(spec);
    if (!p) return 255;
    for (;;) {
        if (auto st = p->reap()) return st->how == mp::exit_status::kind::exited ? st->code : 255;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}
