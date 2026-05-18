#pragma once

#include <string>
#include <vector>

namespace axproxy {

int cmd_start(bool foreground, const std::string& self_path);
int cmd_stop();
int cmd_status();
int cmd_logs();
int cmd_health(const std::string& self_path);
int cmd_providers(const std::string& self_path);
int cmd_doctor(const std::string& self_path);
int cmd_config(const std::vector<std::string>& args);
int cmd_auth(const std::vector<std::string>& args, const std::string& self_path);

} // namespace axproxy
