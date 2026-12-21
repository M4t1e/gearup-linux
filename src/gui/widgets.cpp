#include "widgets.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numeric>

namespace gearup::gui {

int measure_tcp_rtt_ms(const std::string& ip, uint16_t port, int timeout_ms) {
    if (ip.empty() || port == 0) return -1;
    in_addr addr{};
    if (::inet_pton(AF_INET, ip.c_str(), &addr) != 1) return -1;

    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr = addr;
    dst.sin_port = htons(port);

    auto t0 = std::chrono::steady_clock::now();
    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
    int rtt = -1;
    if (rc == 0) {
        rtt = 0;
    } else if (errno == EINPROGRESS) {
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        int pr = ::poll(&pfd, 1, timeout_ms);
        if (pr > 0 && (pfd.revents & POLLOUT)) {
            int so_err = 0;
            socklen_t len = sizeof(so_err);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0);
                rtt = static_cast<int>(std::max<int64_t>(1, elapsed.count()));
            }
        }
    }
    ::close(fd);
    return rtt;
}

// --- ArtCache ---

ArtCache::ArtCache(QObject* parent) : QObject(parent) {
    nam_ = new QNetworkAccessManager(this);
    QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) base = QDir::homePath() + "/.cache/gearup-linux";
    cache_dir_ = base + "/art";
    QDir().mkpath(cache_dir_);
}

QString ArtCache::diskPathForUrl(const QString& url) const {
    QByteArray hash = QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Sha256).toHex();
    return cache_dir_ + "/" + QString::fromLatin1(hash.left(32)) + ".img";
}

QPixmap ArtCache::getOrFetch(const QString& url) {
    if (url.isEmpty()) return {};
    if (auto it = mem_cache_.constFind(url); it != mem_cache_.constEnd()) {
        return it.value();
    }

    QString path = diskPathForUrl(url);
    if (QFile::exists(path)) {
        QPixmap pix;
        if (pix.load(path) && !pix.isNull()) {
            mem_cache_.insert(url, pix);
            return pix;
        }
    }

    if (inflight_.contains(url)) return {};
    QUrl qurl(url);
    if (!qurl.isValid() || (qurl.scheme() != "https" && qurl.scheme() != "http")) {
        return {};
    }

    inflight_.insert(url);
    QNetworkRequest req(qurl);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(8000);
    QNetworkReply* reply = nam_->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, url, path]() {
        inflight_.remove(url);
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) return;
        QByteArray data = reply->readAll();
        if (data.isEmpty() || data.size() > 4 * 1024 * 1024) return;
        QPixmap pix;
        if (!pix.loadFromData(data) || pix.isNull()) return;
        QFile f(path);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(data);
        }
        mem_cache_.insert(url, pix);
        emit artReady(url, pix);
    });
    return {};
}

QPixmap ArtCache::roundedPixmap(const QPixmap& src, const QSize& targetSize, int radius) {
    if (src.isNull() || targetSize.isEmpty()) return {};
    QPixmap scaled = src.scaled(targetSize, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    QPixmap out(targetSize);
    out.fill(Qt::transparent);

    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    QPainterPath clip;
    clip.addRoundedRect(QRectF(0, 0, targetSize.width(), targetSize.height()), radius, radius);
    p.setClipPath(clip);
    int ox = (scaled.width() - targetSize.width()) / 2;
    int oy = (scaled.height() - targetSize.height()) / 2;
    p.drawPixmap(0, 0, scaled, ox, oy, targetSize.width(), targetSize.height());
    return out;
}

// --- PingGraphWidget ---

PingGraphWidget::PingGraphWidget(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMinimumHeight(112);
}

void PingGraphWidget::addSample(double ms) {
    if (!std::isfinite(ms) || ms < 0.0) return;
    samples_.push_back(ms);
    while (samples_.size() > 45) samples_.pop_front();
    update();
}

void PingGraphWidget::clearSamples() {
    samples_.clear();
    update();
}

void PingGraphWidget::setBoostActive(bool active) {
    boost_active_ = active;
    update();
}

void PingGraphWidget::setSubtitle(const QString& text) {
    subtitle_ = text;
    update();
}

double PingGraphWidget::lastPing() const noexcept {
    return samples_.empty() ? -1.0 : samples_.back();
}

double PingGraphWidget::avgPing() const noexcept {
    if (samples_.empty()) return -1.0;
    double sum = std::accumulate(samples_.begin(), samples_.end(), 0.0);
    return sum / static_cast<double>(samples_.size());
}

double PingGraphWidget::jitter() const noexcept {
    if (samples_.size() < 2) return 0.0;
    double diff_sum = 0.0;
    for (std::size_t i = 1; i < samples_.size(); ++i) {
        diff_sum += std::abs(samples_[i] - samples_[i - 1]);
    }
    return diff_sum / static_cast<double>(samples_.size() - 1);
}

void PingGraphWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QPalette& pal = palette();
    QColor bg = pal.color(QPalette::Base);
    QColor border = pal.color(QPalette::Mid);
    border.setAlpha(110);
    QColor textCol = pal.color(QPalette::WindowText);
    QColor mutedCol = pal.color(QPalette::PlaceholderText);
    if (mutedCol.alpha() < 80) {
        mutedCol = textCol;
        mutedCol.setAlpha(140);
    }
    QColor accent = boost_active_ ? QColor(23, 209, 154) : pal.color(QPalette::Highlight);

    QRectF outer = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setBrush(bg);
    p.setPen(QPen(border, 1.0));
    p.drawRoundedRect(outer, 8.0, 8.0);

    const double padL = 38.0;
    const double padR = 12.0;
    const double padT = 14.0;
    const double padB = 14.0;
    QRectF plot(padL, padT, std::max(10.0, width() - padL - padR),
                std::max(10.0, height() - padT - padB));

    if (samples_.empty()) {
        p.setPen(mutedCol);
        p.drawText(outer, Qt::AlignCenter,
                   subtitle_.isEmpty() ? QString("Ожидание замеров задержки...") : subtitle_);
        return;
    }

    double maxVal = 40.0;
    for (double v : samples_) maxVal = std::max(maxVal, v);
    double ceiling = std::ceil((maxVal * 1.25) / 20.0) * 20.0;
    if (ceiling < 40.0) ceiling = 40.0;

    // Horizontal grid lines + labels
    QFont gridFont = font();
    gridFont.setPointSizeF(std::max(8.0, gridFont.pointSizeF() - 2.0));
    p.setFont(gridFont);
    QPen gridPen(border, 1.0, Qt::DashLine);
    for (int i = 0; i <= 2; ++i) {
        double frac = static_cast<double>(i) / 2.0;
        double y = plot.bottom() - frac * plot.height();
        p.setPen(gridPen);
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        p.setPen(mutedCol);
        int val = static_cast<int>(std::round(frac * ceiling));
        p.drawText(QRectF(4, y - 8, padL - 8, 16), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(val));
    }

    // Build smooth line & area gradient
    QPainterPath linePath;
    QPainterPath areaPath;
    const std::size_t n = samples_.size();
    const double stepX = (n > 1) ? (plot.width() / static_cast<double>(n - 1)) : 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        double x = (n == 1) ? plot.center().x() : (plot.left() + static_cast<double>(i) * stepX);
        double norm = std::clamp(samples_[i] / ceiling, 0.0, 1.0);
        double y = plot.bottom() - norm * plot.height();
        if (i == 0) {
            linePath.moveTo(x, y);
            areaPath.moveTo(x, plot.bottom());
            areaPath.lineTo(x, y);
        } else {
            linePath.lineTo(x, y);
            areaPath.lineTo(x, y);
        }
    }
    if (n > 1) {
        areaPath.lineTo(plot.left() + static_cast<double>(n - 1) * stepX, plot.bottom());
        areaPath.closeSubpath();

        QLinearGradient grad(plot.topLeft(), plot.bottomLeft());
        QColor topC = accent;
        topC.setAlpha(95);
        QColor botC = accent;
        botC.setAlpha(8);
        grad.setColorAt(0.0, topC);
        grad.setColorAt(1.0, botC);
        p.fillPath(areaPath, grad);
    }

    p.setPen(QPen(accent, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(linePath);

    // Highlight latest point
    double lastX = (n == 1) ? plot.center().x() : (plot.left() + static_cast<double>(n - 1) * stepX);
    double lastY = plot.bottom() - std::clamp(samples_.back() / ceiling, 0.0, 1.0) * plot.height();
    p.setBrush(accent);
    p.setPen(QPen(bg, 2.0));
    p.drawEllipse(QPointF(lastX, lastY), 4.2, 4.2);
}

// --- BoostActionButton ---

BoostActionButton::BoostActionButton(QWidget* parent) : QPushButton(parent) {
    setCursor(Qt::PointingHandCursor);
    setMinimumSize(220, 52);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(&anim_timer_, &QTimer::timeout, this, [this]() {
        phase_ += 0.11;
        if (phase_ > 6.2831853) phase_ -= 6.2831853;
        update();
    });
}

void BoostActionButton::setVisualState(VisualState state) {
    state_ = state;
    if (state_ == VisualState::Connecting || state_ == VisualState::Active) {
        if (!anim_timer_.isActive()) anim_timer_.start(33);
    } else {
        anim_timer_.stop();
        phase_ = 0.0;
    }
    update();
}

void BoostActionButton::enterEvent(QEnterEvent* event) {
    hovered_ = true;
    update();
    QPushButton::enterEvent(event);
}

void BoostActionButton::leaveEvent(QEvent* event) {
    hovered_ = false;
    update();
    QPushButton::leaveEvent(event);
}

void BoostActionButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    QRectF r = QRectF(rect()).adjusted(3.0, 3.0, -3.0, -3.0);
    const double rad = r.height() / 2.0;

    QColor c1, c2, textCol;
    if (!isEnabled()) {
        c1 = palette().color(QPalette::Button);
        c2 = c1.darker(108);
        textCol = palette().color(QPalette::Disabled, QPalette::ButtonText);
    } else if (state_ == VisualState::Active) {
        c1 = QColor(218, 56, 76);
        c2 = QColor(186, 39, 59);
        if (hovered_) { c1 = c1.lighter(112); c2 = c2.lighter(110); }
        textCol = Qt::white;
    } else if (state_ == VisualState::Connecting) {
        c1 = QColor(217, 140, 26);
        c2 = QColor(190, 114, 16);
        textCol = Qt::white;
    } else {
        // GearUP signature emerald-teal gradient blended cleanly with Breeze
        c1 = QColor(18, 198, 148);
        c2 = QColor(12, 155, 134);
        if (hovered_) { c1 = c1.lighter(110); c2 = c2.lighter(110); }
        textCol = QColor(7, 22, 18);
    }

    if (isEnabled() && (state_ == VisualState::Active || state_ == VisualState::Connecting)) {
        double pulse = 0.5 + 0.5 * std::sin(phase_);
        QColor glow = (state_ == VisualState::Active) ? QColor(23, 209, 154) : QColor(240, 175, 50);
        glow.setAlpha(static_cast<int>(45 + 75 * pulse));
        p.setPen(QPen(glow, 2.5));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r.adjusted(-1.5, -1.5, 1.5, 1.5), rad + 1.5, rad + 1.5);
    }

    QLinearGradient grad(r.topLeft(), r.bottomRight());
    grad.setColorAt(0.0, c1);
    grad.setColorAt(1.0, c2);
    p.setPen(Qt::NoPen);
    p.setBrush(grad);
    p.drawRoundedRect(r, rad, rad);

    // Draw icon (power symbol or spinner) on left
    const double iconCx = r.left() + 26.0;
    const double iconCy = r.center().y();
    p.setPen(QPen(textCol, 2.3, Qt::SolidLine, Qt::RoundCap));
    if (state_ == VisualState::Connecting) {
        QRectF arcRect(iconCx - 8.5, iconCy - 8.5, 17.0, 17.0);
        int startDeg = static_cast<int>(phase_ * 180.0 / 3.14159265) * 16;
        p.drawArc(arcRect, -startDeg, 250 * 16);
    } else {
        QRectF arcRect(iconCx - 8.0, iconCy - 8.0, 16.0, 16.0);
        p.drawArc(arcRect, 125 * 16, 290 * 16);
        p.drawLine(QPointF(iconCx, iconCy - 9.5), QPointF(iconCx, iconCy - 1.5));
    }

    QFont f = font();
    f.setBold(true);
    f.setPointSizeF(std::max(10.0, f.pointSizeF() + 0.5));
    p.setFont(f);
    p.setPen(textCol);
    QRectF textRect = r.adjusted(44.0, 0.0, -14.0, 0.0);
    p.drawText(textRect, Qt::AlignCenter, text());
}

// --- GameCardWidget ---

GameCardWidget::GameCardWidget(const QString& gid,
                               const QString& title,
                               const QString& subtitle,
                               const QString& artUrl,
                               bool selected,
                               bool boosting,
                               QWidget* parent)
    : QFrame(parent),
      gid_(gid),
      title_(title),
      subtitle_(subtitle),
      art_url_(artUrl),
      selected_(selected),
      boosting_(boosting) {
    setFixedSize(222, 142);
    setCursor(Qt::PointingHandCursor);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(10, 8, 10, 10);
    lay->setSpacing(4);

    auto* topRow = new QHBoxLayout();
    topRow->addStretch();
    remove_btn_ = new QPushButton("×", this);
    remove_btn_->setFixedSize(22, 22);
    remove_btn_->setToolTip("Убрать из «Мои игры»");
    remove_btn_->setStyleSheet(
        "QPushButton { background: rgba(15, 20, 28, 170); color: #dce6f5; border: none;"
        " border-radius: 11px; font-weight: 700; padding: 0; }"
        "QPushButton:hover { background: rgba(210, 56, 74, 220); color: white; }");
    connect(remove_btn_, &QPushButton::clicked, this, [this]() { emit removeRequested(gid_); });
    topRow->addWidget(remove_btn_);
    lay->addLayout(topRow);
    lay->addStretch();

    auto* titleLbl = new QLabel(title_, this);
    titleLbl->setStyleSheet("color: #ffffff; font-weight: 700; font-size: 13px; background: transparent;");
    titleLbl->setWordWrap(false);
    lay->addWidget(titleLbl);

    auto* botRow = new QHBoxLayout();
    botRow->setSpacing(6);
    auto* subLbl = new QLabel(subtitle_.isEmpty() ? QString("PC") : subtitle_, this);
    subLbl->setStyleSheet("color: rgba(230, 238, 248, 200); font-size: 11px; background: transparent;");
    botRow->addWidget(subLbl, 1);

    boost_btn_ = new QPushButton(boosting_ ? "Активно" : "Ускорить", this);
    boost_btn_->setFixedHeight(26);
    boost_btn_->setStyleSheet(
        boosting_
            ? "QPushButton { background: #14c694; color: #061813; border: none; border-radius: 6px; padding: 2px 10px; font-weight: 700; font-size: 11px; }"
            : "QPushButton { background: rgba(20, 198, 148, 220); color: #061813; border: none; border-radius: 6px; padding: 2px 10px; font-weight: 700; font-size: 11px; }"
              "QPushButton:hover { background: #22e3ad; }");
    connect(boost_btn_, &QPushButton::clicked, this, [this]() { emit quickBoostRequested(gid_); });
    botRow->addWidget(boost_btn_);
    lay->addLayout(botRow);
}

void GameCardWidget::setCoverPixmap(const QPixmap& pix) {
    cover_ = pix;
    update();
}

void GameCardWidget::setActiveFlags(bool selected, bool boosting) {
    selected_ = selected;
    boosting_ = boosting;
    if (boost_btn_) {
        boost_btn_->setText(boosting_ ? "Активно" : "Ускорить");
    }
    update();
}

void GameCardWidget::enterEvent(QEnterEvent* event) {
    hovered_ = true;
    update();
    QFrame::enterEvent(event);
}

void GameCardWidget::leaveEvent(QEvent* event) {
    hovered_ = false;
    update();
    QFrame::leaveEvent(event);
}

void GameCardWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        emit openRequested(gid_);
    }
    QFrame::mouseReleaseEvent(event);
}

void GameCardWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    QPainterPath clip;
    clip.addRoundedRect(r, 10.0, 10.0);
    p.save();
    p.setClipPath(clip);

    if (!cover_.isNull()) {
        QPixmap scaled = cover_.scaled(size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        int ox = (scaled.width() - width()) / 2;
        int oy = (scaled.height() - height()) / 2;
        p.drawPixmap(0, 0, scaled, ox, oy, width(), height());
    } else {
        QLinearGradient bgGrad(r.topLeft(), r.bottomRight());
        QColor hi = palette().color(QPalette::Highlight);
        QColor base = palette().color(QPalette::AlternateBase);
        bgGrad.setColorAt(0.0, hi.darker(190));
        bgGrad.setColorAt(1.0, base.darker(120));
        p.fillRect(r, bgGrad);
    }

    // Bottom dark gradient scrim for guaranteed legibility on any cover image
    QLinearGradient scrim(QPointF(0, r.top()), QPointF(0, r.bottom()));
    scrim.setColorAt(0.0, QColor(10, 14, 20, 35));
    scrim.setColorAt(0.45, QColor(10, 14, 20, 110));
    scrim.setColorAt(1.0, QColor(8, 12, 18, 232));
    p.fillRect(r, scrim);
    p.restore();

    QColor borderCol = palette().color(QPalette::Mid);
    double borderW = 1.0;
    if (boosting_) {
        borderCol = QColor(23, 209, 154);
        borderW = 2.0;
    } else if (selected_ || hovered_) {
        borderCol = palette().color(QPalette::Highlight);
        borderW = 1.8;
    } else {
        borderCol.setAlpha(120);
    }
    p.setPen(QPen(borderCol, borderW));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(r, 10.0, 10.0);
}

}  // namespace gearup::gui
