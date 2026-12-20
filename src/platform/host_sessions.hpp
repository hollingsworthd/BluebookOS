#pragma once
#include <string>

namespace httplib { class Server; }

// Register only on the private loopback daemon. The LAN proxy forwards its
// own verified client address and origin, never visitor-supplied identity.
void register_host_sessions(httplib::Server& server, int port, const std::string& lan_terminal);
