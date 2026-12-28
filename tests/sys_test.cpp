#include "zero/client/client.hpp"
#include "zero/core/paths.hpp"
#include "zero/sys/sys.hpp"
#include "zt.hpp"

#include <filesystem>

using namespace zero;

TEST("sys: a file:// host is this machine when it's unnamed, localhost, or its name -- any case, with or without its domain") {
    CHECK(sys::same_host("", "box"));
    CHECK(sys::same_host("localhost", "box"));
    CHECK(sys::same_host("LocalHost", "box"));
    CHECK(sys::same_host("box", "box"));
    CHECK(sys::same_host("BOX", "box"));
    CHECK(sys::same_host("box.lan", "box"));
    CHECK(sys::same_host("box", "box.example.com"));
    CHECK(sys::same_host("Mac.local", "mac.local"));
    CHECK(!sys::same_host("other", "box"));
    CHECK(!sys::same_host("boxy", "box"));
    CHECK(!sys::same_host("other.lan", "box.lan"));
    CHECK(sys::same_host("other", ""));  // (our own name unknown: nothing to tell them apart by)
    CHECK(sys::is_this_host(sys::host_name()));
}

TEST("client: a pen read back with a 24-bit colour in it is a truecolor terminal, however it spells one") {
    using client::says_truecolor;
    CHECK(says_truecolor("\x1bP1$r0;48:2::1:2:3m\x1b\\"));  // xterm, foot
    CHECK(says_truecolor("\x1bP1$r48:2:1:2:3m\x1b\\"));     // kitty
    CHECK(says_truecolor("\x1bP1$r0;48;2;1;2;3m\x1b\\"));
    CHECK(says_truecolor("\x1bP1$r0;1;48;2;1;2;3;4m\x1b\\"));
    CHECK(!says_truecolor("\x1bP1$r0m\x1b\\"));             // it knows the question, and kept no such colour
    CHECK(!says_truecolor("\x1bP1$r0;48;5;16m\x1b\\"));     // ...or kept the nearest of its 256
    CHECK(!says_truecolor("\x1bP1$r0;48;2;1;2;30m\x1b\\"));
    CHECK(!says_truecolor("\x1bP1$r0;148;2;1;2;3m\x1b\\"));
    CHECK(!says_truecolor("\x1bP0$r\x1b\\"));
    CHECK(!says_truecolor("\x1b]11;rgb:1e1e/1e1e/2e2e\x1b\\"));
    CHECK(client::truecolor_by_name("kitty(0.42.1)"));
    CHECK(client::truecolor_by_name("iTerm2 3.5.0"));
    CHECK(!client::truecolor_by_name("XTerm(390)"));
    CHECK(!client::truecolor_by_name(""));
}

TEST("links: a file is opened by what it is called here; nothing a click could start is") {
    using paths::link_file;
    for (const bool w : {false, true}) {
        CHECK(link_file("/tmp/a%20note.txt?x#y", w) == "/tmp/a note.txt");
        CHECK(link_file("/home/me/.config/", w) == "/home/me/.config/");
        for (const char* p : {"/tmp/x.desktop", "/tmp/X.EXE", "/tmp/Foo.app/", "/tmp/x%2Ecommand", "/tmp/x.desktop%00.txt", "/tmp/a%1b.txt"})
            CHECK(link_file(p, w).empty());
    }
    CHECK(link_file("/tmp/x.py", false) == "/tmp/x.py");  // (an editor's there; its execute bit is asked elsewhere)
    CHECK(link_file("/C:/Users/me/a.txt", true) == "C:/Users/me/a.txt");
    CHECK(link_file("/C:/Users/me/", true) == "C:/Users/me/");
    for (const char* p : {"/C:/x.py", "/C:/x.exe.", "/C:/x.exe%20", "/C:/x.exe::$DATA", "/C:/x.txt:y.exe", "//server/share/a.txt", "/%5Cserver/share/a.txt", "/C:/x.exe%5C"})
        CHECK(link_file(p, true).empty());
}

TEST("sys: files are read, renamed and removed by names in any language") {
    namespace fs = std::filesystem;
    const std::string dir = fs::temp_directory_path().string() + "/zero-sys-" + std::to_string(sys::current_pid());
    const std::string a = dir + "/Jos\u00e9 \u6f22\u5b57", b = a + ".old";
    CHECK(!sys::read_file(a));
    CHECK(sys::write_private(a, "one\r\ntwo\n"));
    CHECK(sys::read_file(a) == "one\r\ntwo\n");
    CHECK(sys::write_private(b, "older"));
    CHECK(sys::rename_file(a, b));  // (over what's there)
    CHECK(!sys::read_file(a));
    CHECK(sys::read_file(b) == "one\r\ntwo\n");
    CHECK(sys::remove_file(b));
    CHECK(!sys::read_file(b));
    std::error_code ec;
    fs::remove_all(fs::path(dir), ec);
}

TEST("sys: what a running shell is told of where you sit: the session's variables, quoted for any shell; gone ones too") {
    std::set<std::string> told;
    const std::string ssh = zero::sys::session_script({"SSH_TTY=/dev/pts/1", "PATH=/bin", "SDL_VIDEODRIVER=x"}, told);
    CHECK(ssh.find("__zero_env SSH_TTY '/dev/pts/1'\n") != std::string::npos);
    CHECK(ssh.find("__zero_env WAYLAND_DISPLAY\n") != std::string::npos);  // (not there: said, so a stale one goes)
    CHECK(ssh.find("PATH") == std::string::npos);
    const std::string desk = zero::sys::session_script({"WAYLAND_DISPLAY=wayland-1", "QT_QPA_PLATFORM=wayland;xcb", "DISPLAY=:0'; echo x '", "GDK_X=a\nb"}, told);
    CHECK(desk.find("__zero_env WAYLAND_DISPLAY 'wayland-1'\n") != std::string::npos);
    CHECK(desk.find("__zero_env QT_QPA_PLATFORM 'wayland;xcb'\n") != std::string::npos);
    CHECK(desk.find("__zero_env SSH_TTY\n") != std::string::npos);
    CHECK(desk.find("__zero_env SDL_VIDEODRIVER\n") != std::string::npos);  // (told once: its going is told too)
    CHECK(desk.find("echo x") == std::string::npos && desk.find("GDK_X") == std::string::npos);  // (can't be quoted alike everywhere: left out)
    CHECK(zero::sys::session_file(ssh) != zero::sys::session_file(desk) && zero::sys::session_file(ssh).starts_with("# "));
    CHECK(zero::sys::is_session_var("KITTY_WINDOW_ID") && !zero::sys::is_session_var("QT_PLUGIN_PATH") && !zero::sys::is_session_var("EDITOR"));
}
