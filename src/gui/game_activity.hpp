#pragma once

#include "flow_activity.hpp"

#include <QByteArray>
#include <QString>

namespace gearup::gui {

struct GameIdentity {
    QString title;
    QString aliases;
    QString executable;
};

struct GameActivity {
    int instances = 0;
    int64_t first_ms = 0;
    int64_t last_ms = 0;
};

// Match recently delivered replies to sockets owned by the selected game.
// Only the user's processes are inspected. No privileged /proc access is needed.
GameActivity detectGameActivity(const GameIdentity& game, const QByteArray& flows,
                                const QString& procRoot = "/proc");

}  // namespace gearup::gui
