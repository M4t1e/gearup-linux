#include "game_activity.hpp"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <dirent.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>

namespace gearup::gui {
namespace {

struct Flow {
    uint32_t local;
    uint32_t remote;
    uint16_t remotePort;
    FlowActivity activity;
};

using Flows = QMultiHash<uint16_t, Flow>;
using Sockets = QHash<quint64, FlowActivity>;

void merge(FlowActivity& into, const FlowActivity& other) {
    if (!into.first_ms || other.first_ms < into.first_ms) into.first_ms = other.first_ms;
    into.last_ms = std::max(into.last_ms, other.last_ms);
}

void readFlows(const QByteArray& report, Flows& tcp, Flows& udp) {
    const auto now = monotonic_ms();
    for (const auto& entry : report.split(';')) {
        const auto fields = entry.split(':');
        if (fields.size() != 7 || (fields[0] != "t" && fields[0] != "u")) continue;
        const uint16_t port = fields[2].toUShort();
        Flow flow{fields[1].toUInt(),
                  fields[3].toUInt(),
                  fields[4].toUShort(),
                  {fields[5].toLongLong(), fields[6].toLongLong()}};
        if (!port || !flow.remote || !flow.remotePort || flow.activity.first_ms <= 0 ||
            flow.activity.first_ms > flow.activity.last_ms || !flow.activity.recent(now))
            continue;
        (fields[0] == "t" ? tcp : udp).insert(port, flow);
    }
}

// Linux also lists dual-stack clients using IPv4-mapped IPv6 addresses.
bool ipv4(const QByteArray& hex, uint32_t& address) {
    if (hex.size() == 32) {
        if (hex == QByteArray(32, '0')) {
            address = 0;
            return true;
        }
        if (!hex.startsWith("0000000000000000FFFF0000")) return false;
    } else if (hex.size() != 8) {
        return false;
    }
    bool ok = false;
    address = hex.right(8).toUInt(&ok, 16);
    return ok;
}

void matchSockets(const QString& path, const Flows& flows, bool udp, Sockets& sockets) {
    if (flows.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return;
    while (true) {
        auto row = file.readLine();
        if (row.isEmpty()) break;
        char local[33]{}, remote[33]{};
        unsigned port, remotePort, uid;
        unsigned long long inode;
        if (std::sscanf(row.constData(), "%*u: %32[0-9A-Fa-f]:%x %32[0-9A-Fa-f]:%x %*s %*s %*s %*s %u %*u %llu",
                        local, &port, remote, &remotePort, &uid, &inode) != 6 ||
            !inode || uid != getuid() || !flows.contains(port))
            continue;
        uint32_t src, dst;
        if (!ipv4(local, src) || !ipv4(remote, dst)) continue;
        for (auto it = flows.constFind(port); it != flows.cend() && it.key() == port; ++it) {
            // An unconnected UDP socket may be bound to INADDR_ANY.
            if (src != it->local && !(udp && src == 0)) continue;
            if (!(udp && !dst && !remotePort) && (dst != it->remote || remotePort != it->remotePort)) continue;
            merge(sockets[inode], it->activity);
        }
    }
}

QString executableName(QString path) {
    path.replace('\\', '/');
    auto name = path.section('/', -1).toCaseFolded();
    static const QRegularExpression suffix(R"((?:-win(?:32|64)-shipping)?\.(?:exe|x86_64|x86)$)");
    static const QRegularExpression punctuation(R"([^\p{L}\p{N}])");
    return name.remove(suffix).remove(punctuation);
}

QSet<QString> gameNames(const GameIdentity& game) {
    QSet<QString> names{executableName(game.title)};
    for (const auto& alias : game.aliases.split(';', Qt::SkipEmptyParts)) {
        const auto name = executableName(alias);
        if (name.size() >= 3) names.insert(name);
    }
    if (names.contains("counterstrike2")) names.insert("cs2");
    if (names.contains("honkaistarrail")) names.insert("starrail");
    if (names.contains("genshinimpact")) names.insert("yuanshen");
    if (!game.executable.isEmpty()) names = {executableName(game.executable)};
    names.remove(QString());
    // Wine keeps copies of the client's sockets in wineserver. Launchers
    // can also contact game servers before a single game has started.
    for (auto helper : {"wineserver", "wine", "wine64", "steam", "steamwebhelper", "hoyoplay", "launcher",
                        "lutris", "heroic", "gearup", "gearuplinux", "gearuplinuxgui"})
        names.remove(helper);
    return names;
}

bool isGame(const QString& dir, const QSet<QString>& names) {
    QFile comm(dir + "/comm");
    if (!comm.open(QIODevice::ReadOnly)) return false;
    const auto name = comm.readLine().trimmed();
    if (names.contains(executableName(QString::fromUtf8(name)))) return true;
    // TASK_COMM_LEN truncates names like GenshinImpact.exe to 15 bytes.
    if (name.startsWith("wineserver") || (name.size() < 15 && !name.startsWith("wine"))) return false;
    QFile cmd(dir + "/cmdline");
    if (!cmd.open(QIODevice::ReadOnly)) return false;
    auto argv0 = cmd.read(4096);
    const auto end = argv0.indexOf('\0');
    if (end >= 0) argv0.truncate(end);
    return names.contains(executableName(QString::fromUtf8(argv0)));
}

FlowActivity ownedTraffic(const QString& dir, const Sockets& sockets) {
    FlowActivity result;
    auto* fds = opendir(QFile::encodeName(dir + "/fd").constData());
    if (!fds) return result;
    while (auto* fd = readdir(fds)) {
        if (fd->d_name[0] == '.') continue;
        char link[64];
        const auto n = readlinkat(dirfd(fds), fd->d_name, link, sizeof(link) - 1);
        if (n < 0) continue;
        link[n] = 0;
        unsigned long long inode;
        if (std::sscanf(link, "socket:[%llu]", &inode) != 1) continue;
        auto found = sockets.constFind(inode);
        if (found != sockets.cend()) merge(result, *found);
    }
    closedir(fds);
    return result;
}

}  // namespace

GameActivity detectGameActivity(const GameIdentity& game, const QByteArray& flows, const QString& procRoot) {
    Flows tcp, udp;
    readFlows(flows, tcp, udp);
    Sockets sockets;
    matchSockets(procRoot + "/net/tcp", tcp, false, sockets);
    matchSockets(procRoot + "/net/tcp6", tcp, false, sockets);
    matchSockets(procRoot + "/net/udp", udp, true, sockets);
    matchSockets(procRoot + "/net/udp6", udp, true, sockets);
    if (sockets.isEmpty()) return {};

    const auto names = gameNames(game);
    FlowActivity times;
    int count = 0;
    for (const auto& proc : QDir(procRoot).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Unsorted)) {
        if (!proc.fileName().toUInt() || proc.ownerId() != getuid()) continue;
        const auto dir = proc.filePath();
        if (!isGame(dir, names)) continue;
        const auto activity = ownedTraffic(dir, sockets);
        if (!activity.last_ms) continue;
        ++count;
        merge(times, activity);
    }
    return {count, times.first_ms, times.last_ms};
}

}  // namespace gearup::gui
