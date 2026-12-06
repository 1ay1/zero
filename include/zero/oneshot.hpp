#pragma once
#include <string>
#include <vector>

namespace zero::oneshot {
int list(bool tsv = false);
int kill(const std::string& name);
int rename(const std::string& from, const std::string& to);
int create_detached(const std::string& name, const std::vector<std::string>& command, const std::string& cwd);
int kill_server();
int restart_server();
int reference();
}  // namespace zero::oneshot

namespace zero::remote {
/// `zero ssh host [name]`: attach over ssh, installing zero remotely if needed.
int ssh(const std::string& host, const std::string& name, const std::string& prefix, bool install);
}  // namespace zero::remote
