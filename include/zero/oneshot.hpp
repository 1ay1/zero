#pragma once
#include <string>
#include <vector>

namespace zero::oneshot {
int list(bool tsv = false);
int kill(const std::string& name);
int rename(const std::string& from, const std::string& to);
int create_detached(const std::string& name, const std::vector<std::string>& command, const std::string& cwd);
int env(const std::string& shell);
int kill_server();
int restart_server();
int reference();
}  // namespace zero::oneshot
