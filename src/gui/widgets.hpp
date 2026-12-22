#pragma once

#include <QCache>
#include <QPixmap>
#include <QPushButton>
#include <QSet>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <deque>
#include <string>

class QNetworkAccessManager;

namespace gearup::gui {

// Non-blocking POSIX TCP connect RTT probe (returns milliseconds >= 0, or -1 on timeout/error).
int measure_tcp_rtt_ms(const std::string& ip, uint16_t port, int timeout_ms = 1500);

// Asynchronous image loader + disk cache (~/.cache/gearup-linux/art/) for GearUP game covers/logos.
class ArtCache : public QObject {
    Q_OBJECT

public:
    explicit ArtCache(QObject* parent = nullptr);

    QPixmap getOrFetch(const QString& url);

signals:
    void artReady(const QString& url, const QPixmap& pixmap);

private:
    QString diskPathForUrl(const QString& url) const;

    QNetworkAccessManager* nam_ = nullptr;
    QString cache_dir_;
    QCache<QString, QPixmap> mem_cache_{64 * 1024};  // KiB
    QSet<QString> inflight_;
};

// Live ping sparkline graph (GearUP-style latency monitor).
class PingGraphWidget : public QWidget {
    Q_OBJECT

public:
    explicit PingGraphWidget(QWidget* parent = nullptr);

    void addSample(double ms);
    void clearSamples();
    void setBoostActive(bool active);
    void setSubtitle(const QString& text);

    double lastPing() const noexcept;
    double avgPing() const noexcept;
    double jitter() const noexcept;

    QSize sizeHint() const override { return QSize(360, 90); }
    QSize minimumSizeHint() const override { return QSize(180, 68); }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    std::deque<double> samples_;
    bool boost_active_ = false;
    QString subtitle_;
};

enum class Glyph {
    Back,
    Next,
    Menu,
    Close,
    Minimize,
    Search,
    Gamepad,
    Monitor,
    Account,
    Vip,
    Settings,
    Promote,
    Pin,
    Remove,
    Refresh,
    Folder,
    Play,
    Guide,
    Arrow
};
QIcon symbol(Glyph glyph, QColor color = Qt::white);
void drawCover(QPainter& painter, const QRectF& area, const QPixmap& artwork);

class BannerButton : public QPushButton {
    Q_OBJECT
public:
    explicit BannerButton(bool vip, QWidget* parent = nullptr);
    void paintEvent(QPaintEvent*) override;

private:
    bool vip_;
};

class GameCardWidget : public QPushButton {
    Q_OBJECT
public:
    GameCardWidget(const QString& gid, const QString& title, const QString& artUrl, bool large, bool pinned,
                   QWidget* parent = nullptr);
    QString gid() const { return gid_; }
    QString artUrl() const { return art_url_; }
    void setCoverPixmap(const QPixmap& pix) {
        cover_ = pix;
        update();
    }
    void setBoostStatus(const QString& status) {
        boost_status_ = status;
        update();
    }
signals:
    void settingsRequested();
    void pinRequested();
    void promoteRequested();

protected:
    void paintEvent(QPaintEvent*) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    QString gid_;
    QString title_;
    QString art_url_;
    QPixmap cover_;
    bool large_;
    bool pinned_;
    QString boost_status_;
    QWidget* actions_;
};

}  // namespace gearup::gui
