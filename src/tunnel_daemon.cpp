#include "tunnel_daemon.hpp"

#include "crypto.hpp"
#include "flow_activity.hpp"
#include "json.hpp"
#include "proto.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <iterator>
#include <list>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace gearup {

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kTcpBufferCapacity = 65536;
constexpr std::size_t kMaxReplySockets = 256;
constexpr int kMaxEpollEvents = 128;
constexpr uint64_t kUdpEvent = uint64_t{1} << 63;

class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) noexcept : fd_(fd) {}
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            reset();
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }

    int get() const noexcept { return fd_; }
    explicit operator bool() const noexcept { return fd_ >= 0; }
    void reset(int new_fd = -1) noexcept {
        if (fd_ >= 0) ::close(fd_);
        fd_ = new_fd;
    }

private:
    int fd_ = -1;
};

struct EndpointKey {
    uint32_t ipv4_be = 0;
    uint16_t port_be = 0;
    bool operator==(const EndpointKey& other) const noexcept = default;
};

struct EndpointKeyHash {
    std::size_t operator()(const EndpointKey& k) const noexcept {
        uint64_t x = (static_cast<uint64_t>(k.ipv4_be) << 16) | k.port_be;
        x ^= x >> 33;
        x *= 0xff51afd7ed558ccdULL;
        x ^= x >> 33;
        return static_cast<std::size_t>(x);
    }
};

std::string format_ipv4(uint32_t ipv4_be) {
    char buf[INET_ADDRSTRLEN]{};
    in_addr a{};
    a.s_addr = ipv4_be;
    if (!::inet_ntop(AF_INET, &a, buf, sizeof(buf))) return "0.0.0.0";
    return buf;
}

std::string format_ep(EndpointKey ep) {
    return format_ipv4(ep.ipv4_be) + ":" + std::to_string(ntohs(ep.port_be));
}

void set_bypass_mark(int fd) noexcept {
    uint32_t mark = proto::build_9240::kSocketBypassMark;
    (void)::setsockopt(fd, SOL_SOCKET, SO_MARK, &mark, sizeof(mark));
}

struct ByteBuffer {
    std::vector<uint8_t> data;
    std::size_t head = 0;

    std::size_t size() const noexcept { return data.size() - head; }
    bool empty() const noexcept { return head == data.size(); }
    const uint8_t* read_ptr() const noexcept { return data.data() + head; }

    void append(const uint8_t* p, std::size_t n) {
        if (head > 0 && head == data.size()) {
            data.clear();
            head = 0;
        } else if (head > 16384) {
            std::size_t rem = size();
            std::memmove(data.data(), data.data() + head, rem);
            data.resize(rem);
            head = 0;
        }
        data.insert(data.end(), p, p + n);
    }

    void consume(std::size_t n) noexcept {
        head += n;
        if (head >= data.size()) {
            data.clear();
            head = 0;
        }
    }
};

struct TcpConn {
    enum class State {
        ConnectingRelay,
        WaitingReply,
        Relaying,
    };

    uint64_t id = 0;
    uint16_t channel_id = 0;
    UniqueFd client_fd;
    UniqueFd relay_fd;
    EndpointKey client{};
    EndpointKey orig_dst{};
    FlowActivity activity;
    State state = State::ConnectingRelay;
    ByteBuffer to_relay;
    ByteBuffer to_client;
    std::vector<uint8_t> reply_rx;
    bool client_eof = false;
    bool relay_eof = false;
    bool client_shut_wr = false;
    bool relay_shut_wr = false;
    uint32_t client_events = 0;
    uint32_t relay_events = 0;
};

struct UdpFlow {
    EndpointKey client;
    EndpointKey server;
    bool operator==(const UdpFlow&) const noexcept = default;
};

struct UdpFlowHash {
    std::size_t operator()(const UdpFlow& flow) const noexcept {
        return EndpointKeyHash{}(flow.client) ^ (EndpointKeyHash{}(flow.server) << 1);
    }
};

struct UdpSession {
    UdpFlow flow{};
    UniqueFd upstream;
    uint64_t token = 0;
    uint64_t tx = 0;
    uint64_t rx = 0;
    uint64_t mismatches = 0;
    FlowActivity activity;
    Clock::time_point last_active = Clock::now();
};

struct ReplySocketEntry {
    EndpointKey source{};
    UniqueFd fd;
    Clock::time_point last_used = Clock::now();
};

class DaemonImpl {
public:
    DaemonImpl(TunnelConfig cfg, Tun2ProxySession& relay)
        : cfg_(std::move(cfg)), relay_(relay) {}

    int run() {
        in_addr tmp{};
        if (::inet_pton(AF_INET, cfg_.relay_ip.c_str(), &tmp) != 1) {
            std::cerr << "[tunnel] invalid relay IP: " << cfg_.relay_ip << "\n";
            return 1;
        }
        relay_ip_be_ = tmp.s_addr;
        if (::inet_pton(AF_INET, cfg_.listen_ip.c_str(), &tmp) != 1) {
            std::cerr << "[tunnel] invalid listen IP: " << cfg_.listen_ip << "\n";
            return 1;
        }
        listen_ip_be_ = tmp.s_addr;
        if (cfg_.relay_udp_port == 0) cfg_.relay_udp_port = cfg_.relay_tcp_port;

        if (!init_fds()) return 1;

        std::cout << "[gearup-linux] TPROXY active: TCP " << cfg_.listen_ip << ":" << cfg_.listen_tcp_port
                  << ", UDP " << cfg_.listen_ip << ":" << cfg_.listen_udp_port
                  << " -> GearUP relay " << cfg_.relay_ip << ":" << cfg_.relay_tcp_port
                  << " (udp:" << cfg_.relay_udp_port << ")"
                  << " session_id=" << relay_.info().session_id
                  << " udp_xor=" << (relay_.info().udp_encrypt_on ? "on" : "off")
                  << " tcp_xor=" << (relay_.info().tcp_encrypt_on ? "on" : "off") << "\n";
        std::cout << "[boost-ready] session_id=" << relay_.info().session_id
                  << " relay=" << cfg_.relay_ip << ":" << cfg_.relay_tcp_port
                  << " udp=" << cfg_.relay_udp_port << "\n";

        std::array<epoll_event, kMaxEpollEvents> evs{};
        bool running = true;
        while (running) {
            int n = ::epoll_wait(epoll_fd_.get(), evs.data(), static_cast<int>(evs.size()), -1);
            if (n < 0) {
                if (errno == EINTR) continue;
                std::perror("epoll_wait");
                return 1;
            }
            for (int i = 0; i < n; ++i) {
                const auto token = evs[i].data.u64;
                if (token & kUdpEvent) {
                    auto it = udp_sessions_.find(static_cast<uint16_t>(token));
                    if (it != udp_sessions_.end() && it->second.token == token)
                        read_relay_udp(it->second);
                    continue;
                }
                int fd = static_cast<int>(token);
                uint32_t mask = evs[i].events;

                if (fd == signal_fd_.get()) {
                    signalfd_siginfo si{};
                    if (::read(signal_fd_.get(), &si, sizeof(si)) == sizeof(si)) {
                        std::cout << "[gearup-linux] caught signal " << si.ssi_signo << ", shutting down.\n";
                        running = false;
                        break;
                    }
                } else if (stdin_watched_ && fd == STDIN_FILENO) {
                    if (mask & (EPOLLHUP | EPOLLERR)) {
                        std::cout << "[gearup-linux] stdin closed (EOF), shutting down.\n";
                        running = false;
                        break;
                    }
                    char sbuf[128];
                    ssize_t sn = ::read(STDIN_FILENO, sbuf, sizeof(sbuf));
                    if (sn <= 0) {
                        if (sn == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                            std::cout << "[gearup-linux] stdin EOF received, shutting down.\n";
                            running = false;
                            break;
                        }
                    } else {
                        std::string_view sv(sbuf, static_cast<std::size_t>(sn));
                        if (sv.find("STOP") != std::string_view::npos ||
                            sv.find("QUIT") != std::string_view::npos) {
                            std::cout << "[gearup-linux] STOP command received on stdin, shutting down.\n";
                            running = false;
                            break;
                        }
                    }
                } else if (fd == timer_fd_.get()) {
                    uint64_t ticks = 0;
                    if (::read(timer_fd_.get(), &ticks, sizeof(ticks)) > 0) {
                        if (!on_tick()) {
                            running = false;
                            break;
                        }
                    }
                } else if (fd == relay_.fd()) {
                    std::string rerr;
                    if ((mask & (EPOLLERR | EPOLLHUP)) || !relay_.poll_incoming(cfg_.verbose, &rerr)) {
                        std::cerr << "[gearup-linux] relay control connection dropped: " << rerr << "\n";
                        running = false;
                        break;
                    }
                } else if (fd == tcp_listen_fd_.get()) {
                    accept_tproxy_tcp();
                } else if (fd == udp_listen_fd_.get()) {
                    read_tproxy_udp();
                } else {
                    handle_tcp_fd(fd, mask);
                }
            }
        }
        return 0;
    }

private:
    TunnelConfig cfg_;
    Tun2ProxySession& relay_;
    uint32_t relay_ip_be_ = 0;
    uint32_t listen_ip_be_ = 0;

    UniqueFd epoll_fd_;
    UniqueFd signal_fd_;
    UniqueFd timer_fd_;
    UniqueFd tcp_listen_fd_;
    UniqueFd udp_listen_fd_;
    bool stdin_watched_ = false;

    uint64_t next_tcp_id_ = 1;
    uint16_t next_tcp_channel_ = 1;
    uint64_t next_udp_token_ = kUdpEvent | 1;
    std::unordered_map<uint64_t, std::unique_ptr<TcpConn>> tcp_conns_;
    std::unordered_map<int, uint64_t> fd_to_tcp_;

    using UdpSessions = std::unordered_map<uint16_t, UdpSession>;
    std::unordered_map<UdpFlow, uint16_t, UdpFlowHash> flow_to_udp_ch_;
    std::unordered_multimap<EndpointKey, uint16_t, EndpointKeyHash> server_channels_;
    UdpSessions udp_sessions_;

    std::list<ReplySocketEntry> reply_lru_;
    std::unordered_map<EndpointKey, std::list<ReplySocketEntry>::iterator, EndpointKeyHash> reply_map_;

    Clock::time_point last_heartbeat_ = Clock::now();
    Clock::time_point last_stats_ = Clock::now();
    uint64_t tcp_opened_ = 0;
    uint64_t tcp_tx_bytes_ = 0;
    uint64_t tcp_rx_bytes_ = 0;
    uint64_t udp_tx_pkts_ = 0;
    uint64_t udp_rx_pkts_ = 0;

    bool epoll_add(int fd, uint32_t events) {
        epoll_event ev{};
        ev.events = events;
        ev.data.u64 = static_cast<uint64_t>(fd);
        return ::epoll_ctl(epoll_fd_.get(), EPOLL_CTL_ADD, fd, &ev) == 0;
    }

    bool epoll_mod(int fd, uint32_t events) {
        epoll_event ev{};
        ev.events = events;
        ev.data.u64 = static_cast<uint64_t>(fd);
        return ::epoll_ctl(epoll_fd_.get(), EPOLL_CTL_MOD, fd, &ev) == 0;
    }

    void epoll_del(int fd) {
        if (fd >= 0) ::epoll_ctl(epoll_fd_.get(), EPOLL_CTL_DEL, fd, nullptr);
    }

    bool init_fds() {
        epoll_fd_.reset(::epoll_create1(EPOLL_CLOEXEC));
        if (!epoll_fd_) {
            std::perror("epoll_create1");
            return false;
        }

        sigset_t mask{};
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGTERM);
        if (::sigprocmask(SIG_BLOCK, &mask, nullptr) != 0) {
            std::perror("sigprocmask");
            return false;
        }
        signal_fd_.reset(::signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC));
        if (!signal_fd_ || !epoll_add(signal_fd_.get(), EPOLLIN)) {
            std::perror("signalfd");
            return false;
        }

        if (cfg_.exit_on_stdin_eof) {
            int sflags = ::fcntl(STDIN_FILENO, F_GETFL, 0);
            if (sflags >= 0) {
                ::fcntl(STDIN_FILENO, F_SETFL, sflags | O_NONBLOCK);
            }
            if (epoll_add(STDIN_FILENO, EPOLLIN | EPOLLHUP | EPOLLERR)) {
                stdin_watched_ = true;
            }
        }

        timer_fd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC));
        if (!timer_fd_) {
            std::perror("timerfd_create");
            return false;
        }
        itimerspec its{};
        its.it_interval.tv_sec = 1;
        its.it_value.tv_sec = 1;
        if (::timerfd_settime(timer_fd_.get(), 0, &its, nullptr) != 0 ||
            !epoll_add(timer_fd_.get(), EPOLLIN)) {
            std::perror("timerfd_settime");
            return false;
        }

        std::string rerr;
        if (!relay_.set_nonblocking(&rerr) || !epoll_add(relay_.fd(), EPOLLIN)) {
            std::cerr << "[tunnel] failed to add relay control fd to epoll: " << rerr << "\n";
            return false;
        }

        // TCP TPROXY listener
        tcp_listen_fd_.reset(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        if (!tcp_listen_fd_) {
            std::perror("socket(tcp)");
            return false;
        }
        int one = 1;
        ::setsockopt(tcp_listen_fd_.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (::setsockopt(tcp_listen_fd_.get(), SOL_IP, IP_TRANSPARENT, &one, sizeof(one)) != 0) {
            std::perror("setsockopt(IP_TRANSPARENT TCP) - run with sudo or CAP_NET_ADMIN");
            return false;
        }
        sockaddr_in tcp_bind{};
        tcp_bind.sin_family = AF_INET;
        tcp_bind.sin_addr.s_addr = listen_ip_be_;
        tcp_bind.sin_port = htons(cfg_.listen_tcp_port);
        if (::bind(tcp_listen_fd_.get(), reinterpret_cast<sockaddr*>(&tcp_bind), sizeof(tcp_bind)) != 0 ||
            ::listen(tcp_listen_fd_.get(), 256) != 0 ||
            !epoll_add(tcp_listen_fd_.get(), EPOLLIN)) {
            std::perror("bind/listen(tcp TPROXY)");
            return false;
        }

        // UDP TPROXY listener
        udp_listen_fd_.reset(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        if (!udp_listen_fd_) {
            std::perror("socket(udp)");
            return false;
        }
        ::setsockopt(udp_listen_fd_.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (::setsockopt(udp_listen_fd_.get(), SOL_IP, IP_TRANSPARENT, &one, sizeof(one)) != 0 ||
            ::setsockopt(udp_listen_fd_.get(), SOL_IP, IP_RECVORIGDSTADDR, &one, sizeof(one)) != 0) {
            std::perror("setsockopt(IP_TRANSPARENT/IP_RECVORIGDSTADDR UDP)");
            return false;
        }
        int buf_sz = 2 * 1024 * 1024;
        ::setsockopt(udp_listen_fd_.get(), SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));
        sockaddr_in udp_bind{};
        udp_bind.sin_family = AF_INET;
        udp_bind.sin_addr.s_addr = listen_ip_be_;
        udp_bind.sin_port = htons(cfg_.listen_udp_port);
        if (::bind(udp_listen_fd_.get(), reinterpret_cast<sockaddr*>(&udp_bind), sizeof(udp_bind)) != 0 ||
            !epoll_add(udp_listen_fd_.get(), EPOLLIN)) {
            std::perror("bind(udp TPROXY)");
            return false;
        }

        return true;
    }

    bool on_tick() {
        auto now = Clock::now();
        // 60s Tun2ProxySocket keepalive (cmd=4)
        if (std::chrono::duration_cast<std::chrono::seconds>(now - last_heartbeat_).count() >=
            proto::build_9240::kRelayHeartbeatIntervalSec) {
            last_heartbeat_ = now;
            std::string err;
            if (!relay_.send_heartbeat(&err)) {
                std::cerr << "[gearup-linux] relay heartbeat failed: " << err << "\n";
                return false;
            }
            if (cfg_.verbose) {
                std::cout << "[gearup-linux] sent relay heartbeat (cmd=4)\n";
            }
        }

        // Expire idle UDP sessions
        for (auto it = udp_sessions_.begin(); it != udp_sessions_.end();) {
            auto idle = std::chrono::duration_cast<std::chrono::seconds>(now - it->second.last_active).count();
            if (idle >= cfg_.udp_timeout_sec) {
                it = close_udp(it);
            } else {
                ++it;
            }
        }

        if (cfg_.stats_interval_sec > 0 &&
            std::chrono::duration_cast<std::chrono::seconds>(now - last_stats_).count() >=
                cfg_.stats_interval_sec) {
            last_stats_ = now;
            std::ostringstream stats;
            stats << "[stats] tcp_active=" << tcp_conns_.size()
                  << " tcp_total=" << tcp_opened_
                  << " tcp_tx=" << tcp_tx_bytes_ << "B"
                  << " tcp_rx=" << tcp_rx_bytes_ << "B"
                  << " udp_sessions=" << udp_sessions_.size()
                  << " udp_tx=" << udp_tx_pkts_
                  << " udp_rx=" << udp_rx_pkts_;
            if (cfg_.report_activity) {
                // Resolve process ownership in the unprivileged GUI, off the forwarding path.
                stats << " flows=";
                const auto stamp = monotonic_ms();
                for (const auto& [id, c] : tcp_conns_)
                    c->activity.write(stats, stamp, 't', c->client.ipv4_be, ntohs(c->client.port_be),
                                      c->orig_dst.ipv4_be, ntohs(c->orig_dst.port_be));
                for (const auto& [id, s] : udp_sessions_)
                    s.activity.write(stats, stamp, 'u', s.flow.client.ipv4_be, ntohs(s.flow.client.port_be),
                                     s.flow.server.ipv4_be, ntohs(s.flow.server.port_be));
            }
            stats << '\n';
            std::cout << stats.str();
        }
        return true;
    }

    uint16_t alloc_tcp_channel() noexcept {
        uint16_t ch = next_tcp_channel_++;
        if (ch == 0) ch = next_tcp_channel_++;
        return ch;
    }

    UdpSessions::iterator close_udp(UdpSessions::iterator it) {
        const auto& s = it->second;
        if (cfg_.verbose) {
            std::cout << "[udp #" << it->first << "] closed client_port=" << ntohs(s.flow.client.port_be)
                      << " tx=" << s.tx << " rx=" << s.rx << " mismatches=" << s.mismatches << "\n";
        }
        epoll_del(s.upstream.get());
        flow_to_udp_ch_.erase(s.flow);
        const auto [begin, end] = server_channels_.equal_range(s.flow.server);
        for (auto entry = begin; entry != end; ++entry) {
            if (entry->second == it->first) {
                server_channels_.erase(entry);
                break;
            }
        }
        return udp_sessions_.erase(it);
    }

    void evict_oldest_udp() {
        auto oldest = std::min_element(udp_sessions_.begin(), udp_sessions_.end(),
            [](const auto& a, const auto& b) { return a.second.last_active < b.second.last_active; });
        if (oldest != udp_sessions_.end()) close_udp(oldest);
    }

    UdpSession* get_or_open_udp(UdpFlow flow) {
        auto found = flow_to_udp_ch_.find(flow);
        if (found != flow_to_udp_ch_.end()) return &udp_sessions_.at(found->second);
        if (cfg_.max_udp_sessions == 0) return nullptr;
        if (udp_sessions_.size() >= cfg_.max_udp_sessions) evict_oldest_udp();

        // Never reuse a live wire channel. The upper bits distinguish queued
        // epoll events from a previous lifetime of the same channel or fd.
        uint64_t token = 0;
        for (unsigned tries = 0; tries < 65536; ++tries) {
            const auto candidate = next_udp_token_++;
            const auto channel = static_cast<uint16_t>(candidate);
            if (channel && !udp_sessions_.contains(channel)) {
                token = candidate;
                break;
            }
        }
        if (!token) return nullptr;

        UniqueFd fd(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        if (!fd && errno == EMFILE && !udp_sessions_.empty()) {
            evict_oldest_udp();
            fd.reset(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        }
        if (!fd) {
            std::perror("socket(relay_udp)");
            return nullptr;
        }
        int buf_sz = 2 * 1024 * 1024;
        ::setsockopt(fd.get(), SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));
        ::setsockopt(fd.get(), SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));
        set_bypass_mark(fd.get());
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = relay_ip_be_;
        addr.sin_port = htons(cfg_.relay_udp_port);
        epoll_event event{};
        event.events = EPOLLIN;
        event.data.u64 = token;
        if (::connect(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::epoll_ctl(epoll_fd_.get(), EPOLL_CTL_ADD, fd.get(), &event) != 0) {
            std::perror("connect/epoll(relay_udp)");
            return nullptr;
        }

        const auto channel = static_cast<uint16_t>(token);
        auto& s = udp_sessions_[channel];
        s.flow = flow;
        s.token = token;
        s.upstream = std::move(fd);
        flow_to_udp_ch_.emplace(flow, channel);
        server_channels_.emplace(flow.server, channel);
        if (cfg_.verbose) {
            std::cout << "[udp #" << channel << "] client_port=" << ntohs(flow.client.port_be)
                      << " -> " << format_ep(flow.server) << "\n";
        }
        return &s;
    }

    void accept_tproxy_tcp() {
        while (true) {
            sockaddr_in peer{};
            socklen_t plen = sizeof(peer);
            int cfd = ::accept4(tcp_listen_fd_.get(), reinterpret_cast<sockaddr*>(&peer), &plen,
                                SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (cfd < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                std::perror("accept4");
                break;
            }
            UniqueFd client_fd(cfd);
            if (tcp_conns_.size() >= cfg_.max_tcp_conns) {
                continue;
            }

            sockaddr_in orig{};
            socklen_t olen = sizeof(orig);
            if (::getsockname(client_fd.get(), reinterpret_cast<sockaddr*>(&orig), &olen) != 0) {
                continue;
            }
            EndpointKey orig_dst{orig.sin_addr.s_addr, orig.sin_port};

            UniqueFd rfd(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
            if (!rfd) continue;
            int one = 1;
            ::setsockopt(client_fd.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            ::setsockopt(rfd.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            set_bypass_mark(client_fd.get());
            set_bypass_mark(rfd.get());

            sockaddr_in raddr{};
            raddr.sin_family = AF_INET;
            raddr.sin_addr.s_addr = relay_ip_be_;
            raddr.sin_port = htons(cfg_.relay_tcp_port);
            int rc = ::connect(rfd.get(), reinterpret_cast<sockaddr*>(&raddr), sizeof(raddr));
            if (rc != 0 && errno != EINPROGRESS) {
                if (cfg_.verbose) {
                    std::cerr << "[tcp] connect to relay failed: " << std::strerror(errno) << "\n";
                }
                continue;
            }

            auto conn = std::make_unique<TcpConn>();
            conn->id = next_tcp_id_++;
            conn->channel_id = alloc_tcp_channel();
            conn->client_fd = std::move(client_fd);
            conn->relay_fd = std::move(rfd);
            conn->client = {peer.sin_addr.s_addr, peer.sin_port};
            conn->orig_dst = orig_dst;

            auto hs = build_tcp_connect_handshake(relay_.info().session_id,
                                                  format_ipv4(orig_dst.ipv4_be),
                                                  ntohs(orig_dst.port_be),
                                                  conn->channel_id,
                                                  true);
            conn->to_relay.append(hs.data(), hs.size());
            conn->state = (rc == 0) ? TcpConn::State::WaitingReply : TcpConn::State::ConnectingRelay;

            int raw_cfd = conn->client_fd.get();
            int raw_rfd = conn->relay_fd.get();
            conn->client_events = 0;  // wait until relay TCP connect handshake succeeds
            conn->relay_events = EPOLLIN | EPOLLOUT;

            if (!epoll_add(raw_cfd, conn->client_events) || !epoll_add(raw_rfd, conn->relay_events)) {
                epoll_del(raw_cfd);
                epoll_del(raw_rfd);
                continue;
            }

            uint64_t cid = conn->id;
            fd_to_tcp_[raw_cfd] = cid;
            fd_to_tcp_[raw_rfd] = cid;
            tcp_conns_[cid] = std::move(conn);
            ++tcp_opened_;

            if (cfg_.verbose) {
                std::cout << "[tcp #" << cid << "] intercept -> " << format_ep(orig_dst)
                          << " (channel_id=" << tcp_conns_[cid]->channel_id << ")\n";
            }
        }
    }

    void close_tcp(uint64_t cid) {
        auto it = tcp_conns_.find(cid);
        if (it == tcp_conns_.end()) return;
        TcpConn* c = it->second.get();
        if (c->client_fd) {
            epoll_del(c->client_fd.get());
            fd_to_tcp_.erase(c->client_fd.get());
        }
        if (c->relay_fd) {
            epoll_del(c->relay_fd.get());
            fd_to_tcp_.erase(c->relay_fd.get());
        }
        tcp_conns_.erase(it);
    }

    void update_tcp_events(TcpConn& c) {
        uint32_t ce = 0;
        uint32_t re = 0;
        if (c.state == TcpConn::State::ConnectingRelay) {
            re = EPOLLOUT;
        } else if (c.state == TcpConn::State::WaitingReply) {
            re = EPOLLIN | (c.to_relay.empty() ? 0u : EPOLLOUT);
        } else {
            if (!c.client_eof && c.to_relay.size() < kTcpBufferCapacity) ce |= EPOLLIN;
            if (!c.to_client.empty()) ce |= EPOLLOUT;
            if (!c.relay_eof && c.to_client.size() < kTcpBufferCapacity) re |= EPOLLIN;
            if (!c.to_relay.empty()) re |= EPOLLOUT;
        }
        if (ce != c.client_events) {
            c.client_events = ce;
            epoll_mod(c.client_fd.get(), ce);
        }
        if (re != c.relay_events) {
            c.relay_events = re;
            epoll_mod(c.relay_fd.get(), re);
        }
    }

    void handle_tcp_fd(int fd, uint32_t mask) {
        auto fit = fd_to_tcp_.find(fd);
        if (fit == fd_to_tcp_.end()) return;
        uint64_t cid = fit->second;
        auto cit = tcp_conns_.find(cid);
        if (cit == tcp_conns_.end()) return;
        TcpConn& c = *cit->second;

        const bool is_relay = (fd == c.relay_fd.get());

        if (mask & EPOLLERR) {
            close_tcp(cid);
            return;
        }

        if (is_relay && c.state == TcpConn::State::ConnectingRelay) {
            int so_err = 0;
            socklen_t len = sizeof(so_err);
            if (::getsockopt(c.relay_fd.get(), SOL_SOCKET, SO_ERROR, &so_err, &len) != 0 || so_err != 0) {
                if (cfg_.verbose) {
                    std::cerr << "[tcp #" << cid << "] relay connect failed: " << std::strerror(so_err) << "\n";
                }
                close_tcp(cid);
                return;
            }
            c.state = TcpConn::State::WaitingReply;
        }

        if (is_relay && (mask & EPOLLOUT) && !c.to_relay.empty()) {
            ssize_t n = ::send(c.relay_fd.get(), c.to_relay.read_ptr(), c.to_relay.size(), MSG_NOSIGNAL);
            if (n > 0) {
                c.to_relay.consume(static_cast<std::size_t>(n));
                if (c.state == TcpConn::State::Relaying) tcp_tx_bytes_ += static_cast<uint64_t>(n);
            } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close_tcp(cid);
                return;
            }
        }

        if (is_relay && (mask & (EPOLLIN | EPOLLHUP))) {
            uint8_t buf[16384];
            if (c.state == TcpConn::State::WaitingReply) {
                ssize_t n = ::recv(c.relay_fd.get(), buf, sizeof(buf), 0);
                if (n <= 0) {
                    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                        update_tcp_events(c);
                        return;
                    }
                    close_tcp(cid);
                    return;
                }
                c.reply_rx.insert(c.reply_rx.end(), buf, buf + n);
                std::string herr;
                int status = try_consume_tcp_connect_reply(c.reply_rx, &herr);
                if (status < 0) {
                    if (cfg_.verbose) {
                        std::cerr << "[tcp #" << cid << "] relay handshake failed: " << herr << "\n";
                    }
                    close_tcp(cid);
                    return;
                }
                if (status == 1) {
                    c.state = TcpConn::State::Relaying;
                    if (!c.reply_rx.empty()) {
                        if (relay_.info().tcp_encrypt_on) {
                            crypto::xor_in_place(c.reply_rx, relay_.info().xor_key_byte);
                        }
                        c.to_client.append(c.reply_rx.data(), c.reply_rx.size());
                        tcp_rx_bytes_ += c.reply_rx.size();
                        c.reply_rx.clear();
                    }
                    if (cfg_.verbose) {
                        std::cout << "[tcp #" << cid << "] connected via relay -> " << format_ep(c.orig_dst) << "\n";
                    }
                }
            } else if (c.state == TcpConn::State::Relaying) {
                while (c.to_client.size() < kTcpBufferCapacity) {
                    std::size_t space = std::min<std::size_t>(sizeof(buf), kTcpBufferCapacity - c.to_client.size());
                    ssize_t n = ::recv(c.relay_fd.get(), buf, space, 0);
                    if (n > 0) {
                        if (relay_.info().tcp_encrypt_on) {
                            crypto::xor_in_place(std::span<uint8_t>(buf, static_cast<std::size_t>(n)),
                                                 relay_.info().xor_key_byte);
                        }
                        c.to_client.append(buf, static_cast<std::size_t>(n));
                        tcp_rx_bytes_ += static_cast<uint64_t>(n);
                    } else if (n == 0) {
                        c.relay_eof = true;
                        break;
                    } else {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        if (errno == EINTR) continue;
                        close_tcp(cid);
                        return;
                    }
                }
            }
        }

        if (!is_relay && c.state == TcpConn::State::Relaying) {
            if (mask & (EPOLLIN | EPOLLHUP)) {
                uint8_t buf[16384];
                while (c.to_relay.size() < kTcpBufferCapacity) {
                    std::size_t space = std::min<std::size_t>(sizeof(buf), kTcpBufferCapacity - c.to_relay.size());
                    ssize_t n = ::recv(c.client_fd.get(), buf, space, 0);
                    if (n > 0) {
                        if (relay_.info().tcp_encrypt_on) {
                            crypto::xor_in_place(std::span<uint8_t>(buf, static_cast<std::size_t>(n)),
                                                 relay_.info().xor_key_byte);
                        }
                        c.to_relay.append(buf, static_cast<std::size_t>(n));
                    } else if (n == 0) {
                        c.client_eof = true;
                        break;
                    } else {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        if (errno == EINTR) continue;
                        close_tcp(cid);
                        return;
                    }
                }
            }
            if ((mask & EPOLLOUT) && !c.to_client.empty()) {
                ssize_t n = ::send(c.client_fd.get(), c.to_client.read_ptr(), c.to_client.size(), MSG_NOSIGNAL);
                if (n > 0) {
                    c.to_client.consume(static_cast<std::size_t>(n));
                    c.activity.delivered(monotonic_ms());
                } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    close_tcp(cid);
                    return;
                }
            }
        }

        // Flush immediately if buffer became non-empty during Relaying
        if (c.state == TcpConn::State::Relaying) {
            if (!c.to_relay.empty()) {
                ssize_t n = ::send(c.relay_fd.get(), c.to_relay.read_ptr(), c.to_relay.size(), MSG_NOSIGNAL);
                if (n > 0) {
                    c.to_relay.consume(static_cast<std::size_t>(n));
                    tcp_tx_bytes_ += static_cast<uint64_t>(n);
                } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    close_tcp(cid);
                    return;
                }
            }
            if (!c.to_client.empty()) {
                ssize_t n = ::send(c.client_fd.get(), c.to_client.read_ptr(), c.to_client.size(), MSG_NOSIGNAL);
                if (n > 0) {
                    c.to_client.consume(static_cast<std::size_t>(n));
                    c.activity.delivered(monotonic_ms());
                } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    close_tcp(cid);
                    return;
                }
            }
            if (c.client_eof && c.to_relay.empty() && !c.relay_shut_wr) {
                ::shutdown(c.relay_fd.get(), SHUT_WR);
                c.relay_shut_wr = true;
            }
            if (c.relay_eof && c.to_client.empty() && !c.client_shut_wr) {
                ::shutdown(c.client_fd.get(), SHUT_WR);
                c.client_shut_wr = true;
            }
            if (c.client_shut_wr && c.relay_shut_wr) {
                close_tcp(cid);
                return;
            }
        }

        update_tcp_events(c);
    }

    void read_tproxy_udp() {
        uint8_t buf[65535];
        uint8_t cbuf[512];
        while (true) {
            sockaddr_in src{};
            iovec iov{buf, sizeof(buf)};
            msghdr msg{};
            msg.msg_name = &src;
            msg.msg_namelen = sizeof(src);
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = cbuf;
            msg.msg_controllen = sizeof(cbuf);

            ssize_t n = ::recvmsg(udp_listen_fd_.get(), &msg, 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                break;
            }

            sockaddr_in orig_dst{};
            bool has_orig = false;
            for (cmsghdr* cm = CMSG_FIRSTHDR(&msg); cm != nullptr; cm = CMSG_NXTHDR(&msg, cm)) {
                if (cm->cmsg_level == SOL_IP && cm->cmsg_type == IP_ORIGDSTADDR &&
                    cm->cmsg_len >= CMSG_LEN(sizeof(sockaddr_in))) {
                    std::memcpy(&orig_dst, CMSG_DATA(cm), sizeof(orig_dst));
                    has_orig = true;
                    break;
                }
            }
            if (!has_orig) continue;

            EndpointKey client_ep{src.sin_addr.s_addr, src.sin_port};
            EndpointKey dst_ep{orig_dst.sin_addr.s_addr, orig_dst.sin_port};
            auto* sess = get_or_open_udp({client_ep, dst_ep});
            if (!sess) continue;

            auto dgram = proto::encode_new_udp(
                relay_.info().session_id,
                dst_ep.ipv4_be,
                dst_ep.port_be,
                static_cast<uint16_t>(sess->token),
                std::span<const uint8_t>(buf, static_cast<std::size_t>(n)),
                relay_.info().udp_encrypt_on,
                relay_.info().xor_key_byte);

            ssize_t s = ::send(sess->upstream.get(), dgram.data(), dgram.size(), 0);
            if (s == static_cast<ssize_t>(dgram.size())) {
                sess->last_active = Clock::now();
                ++sess->tx;
                ++udp_tx_pkts_;
            }
        }
    }

    int get_reply_socket(EndpointKey source) {
        auto it = reply_map_.find(source);
        if (it != reply_map_.end()) {
            it->second->last_used = Clock::now();
            reply_lru_.splice(reply_lru_.begin(), reply_lru_, it->second);
            return it->second->fd.get();
        }
        if (reply_lru_.size() >= kMaxReplySockets) {
            auto& back = reply_lru_.back();
            reply_map_.erase(back.source);
            reply_lru_.pop_back();
        }

        UniqueFd fd(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        if (!fd) return -1;
        int one = 1;
        ::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (::setsockopt(fd.get(), SOL_IP, IP_TRANSPARENT, &one, sizeof(one)) != 0) {
            return -1;
        }
        ::setsockopt(fd.get(), SOL_IP, IP_FREEBIND, &one, sizeof(one));
        set_bypass_mark(fd.get());

        sockaddr_in bind_addr{};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_addr.s_addr = source.ipv4_be;
        bind_addr.sin_port = source.port_be;
        if (::bind(fd.get(), reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) != 0) {
            return -1;
        }

        reply_lru_.push_front(ReplySocketEntry{source, std::move(fd), Clock::now()});
        reply_map_[source] = reply_lru_.begin();
        return reply_lru_.front().fd.get();
    }

    UdpSession* udp_recipient(UdpSession& owner, EndpointKey server, uint16_t channel) {
        // The return port isolates clients even when the relay repeats or omits a channel ID.
        if (server == owner.flow.server) return &owner;

        // Some replies may arrive on a different uplink. Validate the server
        // as well as the channel before handing data to another socket.
        if (channel != 0) {
            auto it = udp_sessions_.find(channel);
            if (it == udp_sessions_.end()) return nullptr;
            if (it->second.flow.server == server) return &it->second;
        }
        // Without a usable ID, the server alone is safe only for a unique flow.
        const auto [begin, end] = server_channels_.equal_range(server);
        if (begin == end || std::next(begin) != end) return nullptr;
        return &udp_sessions_.at(begin->second);
    }

    void read_relay_udp(UdpSession& owner) {
        uint8_t buf[65535];
        while (true) {
            ssize_t n = ::recv(owner.upstream.get(), buf, sizeof(buf), 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                break;
            }
            if (n < static_cast<ssize_t>(proto::build_9240::kNewUdpHeaderBytes)) continue;

            auto pkt = proto::decode_new_udp(
                std::span<const uint8_t>(buf, static_cast<std::size_t>(n)),
                relay_.info().udp_encrypt_on,
                relay_.info().xor_key_byte);
            if (!pkt || pkt->session_id != relay_.info().session_id) continue;

            EndpointKey src_ep{pkt->ipv4_be, pkt->port_be};
            auto* sess = udp_recipient(owner, src_ep, pkt->channel_id);
            if (!sess) continue;
            if (pkt->channel_id != static_cast<uint16_t>(sess->token) || sess != &owner) ++sess->mismatches;

            int reply_fd = get_reply_socket(src_ep);
            if (reply_fd < 0) continue;

            sockaddr_in dst{};
            dst.sin_family = AF_INET;
            dst.sin_addr.s_addr = sess->flow.client.ipv4_be;
            dst.sin_port = sess->flow.client.port_be;
            ssize_t sent = ::sendto(reply_fd, pkt->payload.data(), pkt->payload.size(), 0,
                                    reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
            if (sent >= 0) {
                sess->last_active = Clock::now();
                ++sess->rx;
                ++udp_rx_pkts_;
                if (sent > 0) sess->activity.delivered(monotonic_ms());
            }
        }
    }
};

}  // namespace

std::vector<uint8_t> build_tcp_connect_handshake(uint32_t session_id,
                                                 std::string_view dst_ip,
                                                 uint16_t dst_port,
                                                 uint16_t channel_id,
                                                 bool need_response) {
    // Matches tun2proxy.dll @ 0x100454b0 (note server expects exact key spelling "need_responce").
    JsonValue j = JsonValue::object();
    j["session_id"] = session_id;
    j["dst_ip"] = std::string(dst_ip);
    j["dst_port"] = static_cast<int64_t>(dst_port);
    j["need_responce"] = need_response ? 1 : 0;
    j["via_acclink"] = 0;
    j["channel_id"] = static_cast<int64_t>(channel_id);

    std::string body_str = j.dump();
    proto::ProxyPacket pkt;
    pkt.command = proto::build_9240::kProxyCmdTcpConnect;
    pkt.body.assign(body_str.begin(), body_str.end());
    return proto::frame_u32be(proto::encode_proxy_packet(pkt));
}

int try_consume_tcp_connect_reply(std::vector<uint8_t>& rx_buf, std::string* err) {
    if (rx_buf.size() < 4) return 0;
    uint32_t len_be = 0;
    std::memcpy(&len_be, rx_buf.data(), 4);
    uint32_t len = ntohl(len_be);
    if (len == 0 || len > 65536u) {
        if (err) *err = "invalid TCP handshake reply len=" + std::to_string(len);
        return -1;
    }
    if (rx_buf.size() < 4u + len) return 0;

    auto pkt = proto::decode_proxy_packet(std::span<const uint8_t>(rx_buf.data() + 4, len));
    rx_buf.erase(rx_buf.begin(), rx_buf.begin() + static_cast<std::ptrdiff_t>(4u + len));
    if (!pkt) {
        if (err) *err = "failed to decode TCP handshake ProxyPacket";
        return -1;
    }

    std::string_view body(reinterpret_cast<const char*>(pkt->body.data()), pkt->body.size());
    auto j = JsonValue::parse(body);
    if (!j || !j->is_object() || !j->contains("result")) {
        if (err) *err = "missing 'result' in TCP handshake reply: " + std::string(body);
        return -1;
    }
    int res = static_cast<int>(j->find("result")->as_int(-1));
    if (res != 0) {
        if (err) *err = "TCP connect rejected result=" + std::to_string(res) + ": " + std::string(body);
        return -1;
    }
    return 1;
}

TunnelDaemon::TunnelDaemon(TunnelConfig cfg, Tun2ProxySession& relay_session)
    : cfg_(std::move(cfg)), relay_session_(relay_session) {}

int TunnelDaemon::run() {
    DaemonImpl impl(cfg_, relay_session_);
    return impl.run();
}

}  // namespace gearup
