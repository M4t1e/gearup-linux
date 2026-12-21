#include "steam.hpp"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSet>

namespace gearup::gui {
namespace {

QString readText(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(1024 * 1024)) : QString();
}

QString nameKey(const QString& name) {
    static const QRegularExpression punctuation(R"([^\p{L}\p{N}])");
    return name.toCaseFolded().remove(punctuation);
}

}  // namespace

QStringList SteamLibrary::defaultRoots() {
    const auto home = QDir::homePath();
    return {home + "/.local/share/Steam", home + "/.steam/steam",
            home + "/.var/app/com.valvesoftware.Steam/.local/share/Steam"};
}

void SteamLibrary::refresh(const QStringList& roots) {
    ids_.clear();
    static const QRegularExpression pathPattern(R"re("path"\s+"([^"]+)")re");
    static const QRegularExpression manifestPattern(R"(^appmanifest_([0-9]+)\.acf$)");
    static const QRegularExpression namePattern(R"re("name"\s+"([^"]+)")re");
    QSet<QString> folders;
    for (const auto& root : roots) {
        const auto dir = QDir(root + "/steamapps").canonicalPath();
        if (dir.isEmpty() || folders.contains(dir)) continue;
        folders.insert(dir);
        const auto libraries = readText(dir + "/libraryfolders.vdf");
        auto it = pathPattern.globalMatch(libraries);
        while (it.hasNext()) {
            const auto path = it.next().captured(1);
            if (QDir::isAbsolutePath(path)) folders.insert(path + "/steamapps");
        }
    }
    for (const auto& folder : folders) {
        const QDir dir(folder);
        for (const auto& file : dir.entryList({"appmanifest_*.acf"}, QDir::Files)) {
            const auto id = manifestPattern.match(file).captured(1);
            if (id.isEmpty()) continue;
            const auto key = nameKey(namePattern.match(readText(dir.filePath(file))).captured(1));
            if (key.isEmpty()) continue;
            if (ids_.contains(key) && ids_.value(key) != id)
                ids_[key].clear();
            else
                ids_[key] = id;
        }
    }
}

QString SteamLibrary::appId(const QString& name) const {
    return ids_.value(nameKey(name));
}

}  // namespace gearup::gui
