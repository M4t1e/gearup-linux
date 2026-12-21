#pragma once

#include <QHash>
#include <QStringList>

namespace gearup::gui {

// Map only installed Steam applications, using names from local app manifests.
class SteamLibrary {
public:
    void refresh(const QStringList& roots = defaultRoots());
    QString appId(const QString& name) const;
    static QStringList defaultRoots();

private:
    QHash<QString, QString> ids_;
};

}  // namespace gearup::gui
