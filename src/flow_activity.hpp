#pragma once

#include <chrono>
#include <cstdint>
#include <ostream>

namespace gearup {

// Both the tunnel and the desktop client use the same monotonic clock on Linux.
inline int64_t monotonic_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// A game may go quiet for a few seconds between updates. Do not use the
// much longer UDP session timeout (or an open TCP connection) as activity.
struct FlowActivity {
    static constexpr int64_t idle_ms = 10000;
    int64_t first_ms = 0;
    int64_t last_ms = 0;

    bool recent(int64_t now) const { return last_ms > 0 && now >= last_ms && now - last_ms < idle_ms; }

    void delivered(int64_t now) {
        if (!recent(now)) first_ms = now;
        last_ms = now;
    }

    // GUI-only suffix to [stats]. IPv4 addresses use the same native
    // representation as /proc/net, ports are in host order.
    void write(std::ostream& out, int64_t now, char protocol, uint32_t local, uint16_t local_port,
               uint32_t remote, uint16_t remote_port) const {
        if (!recent(now)) return;
        out << protocol << ':' << local << ':' << local_port << ':' << remote << ':' << remote_port << ':'
            << first_ms << ':' << last_ms << ';';
    }
};

}  // namespace gearup
