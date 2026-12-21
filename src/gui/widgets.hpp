#pragma once

#include <QFrame>
#include <QHash>
#include <QPixmap>
#include <QPushButton>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <cstdint>
#include <deque>
#include <string>

class QLabel;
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
    static QPixmap roundedPixmap(const QPixmap& src, const QSize& targetSize, int radius);

signals:
    void artReady(const QString& url, const QPixmap& pixmap);

private:
    QString diskPathForUrl(const QString& url) const;

    QNetworkAccessManager* nam_ = nullptr;
    QString cache_dir_;
    QHash<QString, QPixmap> mem_cache_;
    QSet<QString> inflight_;
};

// Native KDE palette-aware live ping sparkline graph (GearUP-style latency monitor).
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

    QSize sizeHint() const override { return QSize(360, 128); }
    QSize minimumSizeHint() const override { return QSize(220, 108); }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    std::deque<double> samples_;
    bool boost_active_ = false;
    QString subtitle_;
};

// GearUP-style native Qt6 Boost button with smooth pulsing active indicator (0% CPU when idle).
class BoostActionButton : public QPushButton {
    Q_OBJECT

public:
    enum class VisualState {
        Idle,
        Connecting,
        Active,
    };

    explicit BoostActionButton(QWidget* parent = nullptr);

    void setVisualState(VisualState state);
    VisualState visualState() const noexcept { return state_; }

    QSize sizeHint() const override { return QSize(230, 52); }

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    VisualState state_ = VisualState::Idle;
    bool hovered_ = false;
    double phase_ = 0.0;
    QTimer anim_timer_;
};

// GearUP-style visual game cover card for "Мои игры" grid.
class GameCardWidget : public QFrame {
    Q_OBJECT

public:
    GameCardWidget(const QString& gid,
                   const QString& title,
                   const QString& subtitle,
                   const QString& artUrl,
                   bool selected,
                   bool boosting,
                   QWidget* parent = nullptr);

    QString gid() const { return gid_; }
    QString artUrl() const { return art_url_; }
    void setCoverPixmap(const QPixmap& pix);
    void setActiveFlags(bool selected, bool boosting);

signals:
    void openRequested(const QString& gid);
    void quickBoostRequested(const QString& gid);
    void removeRequested(const QString& gid);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    QString gid_;
    QString title_;
    QString subtitle_;
    QString art_url_;
    QPixmap cover_;
    bool selected_ = false;
    bool boosting_ = false;
    bool hovered_ = false;

    QPushButton* boost_btn_ = nullptr;
    QPushButton* remove_btn_ = nullptr;
};

}  // namespace gearup::gui
