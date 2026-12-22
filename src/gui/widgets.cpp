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
                auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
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
    if (auto* pix = mem_cache_.object(url)) return *pix;

    QString path = diskPathForUrl(url);
    if (QFile::exists(path)) {
        QPixmap pix;
        if (pix.load(path) && !pix.isNull()) {
            mem_cache_.insert(url, new QPixmap(pix), pix.width() * pix.height() / 256 + 1);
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
        mem_cache_.insert(url, new QPixmap(pix), pix.width() * pix.height() / 256 + 1);
        emit artReady(url, pix);
    });
    return {};
}

// --- PingGraphWidget ---

PingGraphWidget::PingGraphWidget(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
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

    QColor bg(11, 20, 44, 130);
    QColor border("#263857");
    QColor mutedCol("#95a7c9");
    QColor accent(boost_active_ ? "#2cedca" : "#14caff");

    QRectF outer = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setBrush(bg);
    p.setPen(QPen(border, 1.0));
    p.drawRoundedRect(outer, 8.0, 8.0);

    const double padL = 38.0;
    const double padR = 12.0;
    const double padT = 14.0;
    const double padB = 14.0;
    QRectF plot(padL, padT, std::max(10.0, width() - padL - padR), std::max(10.0, height() - padT - padB));

    if (samples_.empty()) {
        p.setPen(mutedCol);
        p.drawText(outer, Qt::AlignCenter,
                   subtitle_.isEmpty() ? tr("Waiting for latency measurements…") : subtitle_);
        return;
    }

    double maxVal = 40.0;
    for (double v : samples_) maxVal = std::max(maxVal, v);
    double ceiling = std::ceil((maxVal * 1.25) / 20.0) * 20.0;
    if (ceiling < 40.0) ceiling = 40.0;

    // Horizontal grid lines + labels
    QFont gridFont = font();
    gridFont.setPixelSize(11);
    p.setFont(gridFont);
    QPen gridPen(border, 1.0, Qt::DashLine);
    for (int i = 0; i <= 2; ++i) {
        double frac = static_cast<double>(i) / 2.0;
        double y = plot.bottom() - frac * plot.height();
        p.setPen(gridPen);
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        p.setPen(mutedCol);
        int val = static_cast<int>(std::round(frac * ceiling));
        p.drawText(QRectF(4, y - 8, padL - 8, 16), Qt::AlignRight | Qt::AlignVCenter, QString::number(val));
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

QIcon symbol(Glyph glyph, QColor color) {
    QPixmap image(96, 96);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.scale(4, 4);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const QColor blue("#04d4ff");
    switch (glyph) {
        case Glyph::Next:
        case Glyph::Back:
            if (glyph == Glyph::Next) {
                p.translate(24, 0);
                p.scale(-1, 1);
            }
            p.drawPolyline(QPolygonF{{15, 4}, {7, 12}, {15, 20}});
            break;
        case Glyph::Menu:
            p.drawLine(4, 5, 20, 5);
            p.drawLine(4, 12, 20, 12);
            p.drawLine(4, 19, 16, 19);
            break;
        case Glyph::Close:
            p.drawLine(5, 5, 19, 19);
            p.drawLine(19, 5, 5, 19);
            break;
        case Glyph::Minimize:
            p.drawLine(4, 12, 20, 12);
            break;
        case Glyph::Search:
            p.drawEllipse(QRectF(2, 2, 17, 17));
            p.drawLine(17, 17, 22, 22);
            break;
        case Glyph::Gamepad: {
            QPainterPath path;
            path.moveTo(6, 4);
            path.lineTo(18, 4);
            path.quadTo(20, 4, 20.5, 7);
            path.lineTo(23, 18);
            path.cubicTo(23, 22, 18, 21, 16, 18);
            path.lineTo(8, 18);
            path.cubicTo(6, 21, 1, 22, 1, 18);
            path.lineTo(3.5, 7);
            path.quadTo(4, 4, 6, 4);
            p.drawPath(path);
            p.drawLine(6, 11, 10, 11);
            p.drawLine(8, 9, 8, 13);
            p.setPen(QPen(blue, 1.7));
            p.drawEllipse(QPointF(16.5, 11), 2, 2);
            break;
        }
        case Glyph::Monitor:
            p.drawRoundedRect(QRectF(1, 3, 22, 15), 2, 2);
            p.drawLine(12, 18, 12, 21);
            p.drawLine(7, 21, 17, 21);
            p.setPen(QPen(blue, 1.7));
            p.drawPolyline(QPolygonF{{4, 11}, {7, 11}, {10, 7}, {13, 14}, {16, 10}, {20, 10}});
            break;
        case Glyph::Account: {
            QLinearGradient bg(0, 0, 20, 24);
            bg.setColorAt(0, QColor("#753ce8"));
            bg.setColorAt(1, QColor("#231856"));
            p.setBrush(bg);
            p.setPen(QPen(QColor("#8673fb"), 0.8));
            p.drawEllipse(QPointF(12, 12), 11, 11);
            p.setPen(Qt::NoPen);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(12, 10), 5.4, 5.4);
            p.drawChord(QRectF(4, 14, 16, 13), 0, 180 * 16);
            p.setPen(QPen(QColor("#5131aa"), 1.5));
            p.drawLine(9, 10, 12, 10);
            p.drawLine(10.5, 8.5, 10.5, 11.5);
            p.drawPoint(15, 10);
            break;
        }
        case Glyph::Vip:
            p.setBrush(QColor("#ffaf0b"));
            p.setPen(Qt::NoPen);
            p.drawPolygon(QPolygonF{{1, 9}, {6, 3}, {18, 3}, {23, 9}, {12, 22}});
            p.setPen(QPen(Qt::white, 2.3));
            p.drawPolyline(QPolygonF{{7, 8}, {12, 15}, {17, 8}});
            break;
        case Glyph::Settings:
            p.drawPolygon(QPolygonF{{3, 7}, {12, 2}, {21, 7}, {21, 17}, {12, 22}, {3, 17}});
            p.drawEllipse(QPointF(12, 12), 3.5, 3.5);
            break;
        case Glyph::Promote:
            p.drawLine(4, 3, 20, 3);
            p.drawPolyline(QPolygonF{{4, 14}, {12, 6}, {20, 14}});
            p.drawLine(12, 6, 12, 22);
            break;
        case Glyph::Pin:
            p.drawLine(5, 12, 19, 12);
            p.drawLine(12, 5, 12, 19);
            break;
        case Glyph::Remove:
            p.drawEllipse(QPointF(12, 12), 10, 10);
            p.drawLine(8, 8, 16, 16);
            p.drawLine(8, 16, 16, 8);
            break;
        case Glyph::Refresh:
            p.drawArc(QRectF(3, 3, 18, 18), 45 * 16, 285 * 16);
            p.drawPolyline(QPolygonF{{19, 1}, {19, 6}, {14, 6}});
            break;
        case Glyph::Folder:
            p.drawPolygon(QPolygonF{{2, 5}, {9, 5}, {11, 8}, {22, 8}, {22, 20}, {2, 20}});
            break;
        case Glyph::Play:
            p.setBrush(color);
            p.drawPolygon(QPolygonF{{6, 4}, {19, 12}, {6, 20}});
            break;
        case Glyph::Guide:
            p.drawEllipse(QPointF(12, 12), 10, 10);
            p.drawLine(12, 11, 12, 17);
            p.drawPoint(12, 7);
            break;
        case Glyph::Arrow:
            p.drawEllipse(QPointF(12, 12), 10, 10);
            p.setPen(QPen(blue, 2));
            p.drawLine(6, 12, 17, 12);
            p.drawPolyline(QPolygonF{{12, 7}, {17, 12}, {12, 17}});
            break;
    }
    return QIcon(image);
}

void drawCover(QPainter& painter, const QRectF& area, const QPixmap& artwork) {
    if (artwork.isNull() || area.isEmpty()) return;
    const auto sourceSize = area.size().scaled(artwork.size(), Qt::KeepAspectRatio);
    QRectF source({}, sourceSize);
    source.moveCenter(QRectF(artwork.rect()).center());
    painter.drawPixmap(area, artwork, source);
}

static void setFontSize(QPainter& p, int size, bool bold = false, bool italic = false) {
    auto f = p.font();
    f.setPixelSize(size);
    f.setBold(bold);
    f.setItalic(italic);
    p.setFont(f);
}

BannerButton::BannerButton(bool vip, QWidget* parent) : QPushButton(parent), vip_(vip) {
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    setCursor(Qt::PointingHandCursor);
}

void BannerButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    p.scale(width() / (vip_ ? 218.0 : 450.0), height() / 136.0);
    const QRectF area(0, 0, vip_ ? 218 : 450, 136);
    QPainterPath clip;
    clip.addRoundedRect(area, 7, 7);
    p.setClipPath(clip);
    QLinearGradient fill(area.topLeft(), vip_ ? area.topRight() : area.bottomLeft());
    fill.setColorAt(0, QColor(vip_ ? "#f88438" : "#202e87"));
    fill.setColorAt(1, QColor(vip_ ? "#ffcd70" : "#0d1744"));
    p.fillRect(area, fill);
    p.setPen(Qt::NoPen);
    if (vip_) {
        p.setBrush(QColor(255, 241, 180, 45));
        p.drawPolygon(QPolygonF{{0, 0}, {140, 0}, {96, 136}, {0, 136}});
        p.setBrush(QColor("#ffdd90"));
        p.drawPolygon(QPolygonF{{113, 95}, {207, 41}, {154, 95}});
        p.drawPolygon(QPolygonF{{113, 95}, {183, 117}, {177, 102}, {207, 151}});
        p.drawPolygon(QPolygonF{{207, 41}, {207, 139}, {192, 79}, {176, 87}});
        setFontSize(p, 33, true, true);
        p.setPen(QColor("#ed9643"));
        p.drawText(145, 41, "VIP");
        p.setPen(Qt::white);
        p.drawText(144, 38, "VIP");
        p.setBrush(Qt::white);
        p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygonF{{17, 38}, {24, 45}, {32, 34}, {40, 45}, {47, 38}, {44, 55}, {20, 55}});
        p.fillRect(20, 57, 24, 2, Qt::white);
        setFontSize(p, 18, true);
        p.setPen(Qt::white);
        p.drawText(QRectF(16, 67, 190, 56), Qt::AlignVCenter, text());
    } else {
        // Isometric stack of circuit boards with a luminous GearUP mark.
        p.setBrush(QColor(53, 145, 255, 32));
        p.drawPolygon(QPolygonF{{288, 0}, {449, 0}, {376, 129}, {341, 129}});
        p.setPen(QPen(QColor(73, 178, 255, 86), 0.8));
        for (int i = 0; i < 6; ++i) {
            p.drawPolyline(QPolygonF{{245., 75. + i * 7}, {280., 75. + i * 7}, {338., 109. + i * 7}});
            p.drawLine(392, 98 + i * 7, 450, 65 + i * 7);
        }
        p.setBrush(QColor("#55acff"));
        for (auto point : {QPointF(302, 14), QPointF(326, 29), QPointF(389, 19), QPointF(411, 8)})
            p.drawEllipse(point, 2.5, 2.5);
        p.save();
        p.translate(360, 50);
        for (int i = 4; i >= 0; --i) {
            p.save();
            p.translate(0, 10 * i);
            p.scale(1, .52);
            p.rotate(45);
            p.setPen(QPen(QColor("#5acaff"), 1));
            p.setBrush(QColor(i == 0 ? "#68c7ff" : i == 1 ? "#164998" : "#102967"));
            p.drawRoundedRect(QRectF(-43, -43, 86, 86), 5, 5);
            if (i == 0) {
                p.drawPixmap(QRect(-31, -31, 62, 62), QIcon(":/assets/gearup-linux.svg").pixmap(144, 144));
            }
            p.restore();
        }
        p.restore();
        p.setPen(QColor("#6ddcff"));
        setFontSize(p, 13, true);
        p.drawText(20, 32, "GEARUP  /  LINUX");
        setFontSize(p, 22, true);
        p.setPen(Qt::white);
        p.drawText(19, 67, tr("How to boost a game"));
        p.setPen(QColor("#a9cbff"));
        setFontSize(p, 14);
        p.drawText(20, 96, tr("Open the guide"));
        symbol(Glyph::Next, QColor("#8adcff")).paint(&p, 180, 84, 15, 15);
    }
    if (underMouse() || hasFocus()) p.fillRect(area, QColor(255, 255, 255, 22));
}

GameCardWidget::GameCardWidget(const QString& gid, const QString& title, const QString& artUrl, bool large,
                               bool pinned, QWidget* parent)
    : QPushButton(parent), gid_(gid), title_(title), art_url_(artUrl), large_(large), pinned_(pinned) {
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    setCursor(Qt::PointingHandCursor);
    setAccessibleName(title);
    setToolTip(title);
    setAutoDefault(false);
    actions_ = new QWidget(this);
    auto* row = new QHBoxLayout(actions_);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    const auto action = [&](Glyph glyph, const QString& tip, auto callback) {
        auto* b = new QPushButton(symbol(glyph), "", actions_);
        b->setObjectName("cardTool");
        b->setFixedSize(26, 26);
        b->setIconSize({18, 18});
        b->setToolTip(tip);
        b->setAccessibleName(tip);
        b->setFocusPolicy(Qt::NoFocus);
        row->addWidget(b);
        connect(b, &QPushButton::clicked, this, callback);
    };
    action(Glyph::Settings, tr("Region and settings"), &GameCardWidget::settingsRequested);
    if (pinned_) action(Glyph::Promote, tr("Move to first position"), &GameCardWidget::promoteRequested);
    action(pinned_ ? Glyph::Remove : Glyph::Pin, pinned_ ? tr("Remove from my games") : tr("Add to my games"),
           &GameCardWidget::pinRequested);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(7, 8, 7, 0);
    v->addWidget(actions_, 0, Qt::AlignTop | Qt::AlignRight);
    v->addStretch();
    actions_->hide();
}

void GameCardWidget::enterEvent(QEnterEvent* event) {
    actions_->show();
    QPushButton::enterEvent(event);
    update();
}
void GameCardWidget::leaveEvent(QEvent* event) {
    actions_->hide();
    QPushButton::leaveEvent(event);
    update();
}

void GameCardWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    const int labelHeight = large_ ? 56 : 34;
    const bool hover = underMouse() || hasFocus();
    const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -labelHeight);
    QPainterPath clip;
    clip.addRoundedRect(r, 6, 6);
    p.save();
    p.setClipPath(clip);
    const int hue = (qHash(gid_, 0) % 265) + 45;
    QLinearGradient bg(r.topRight(), r.bottomLeft());
    bg.setColorAt(0, QColor::fromHsv(hue, 165, 180));
    bg.setColorAt(1, QColor("#121b3b"));
    p.fillRect(r, bg);
    if (cover_.isNull()) {
        p.setPen(QPen(QColor(255, 255, 255, 23), 1));
        for (int i = 0; i < 17; ++i) p.drawEllipse(r.topRight(), 54 + 14 * i, 54 + 14 * i);
        p.setPen(Qt::white);
        int pixels = large_ ? 23 : 16;
        setFontSize(p, pixels, true);
        for (const auto& word : title_.toUpper().split(' ')) {
            while (pixels > 11 && p.fontMetrics().horizontalAdvance(word) > r.width() - 16)
                setFontSize(p, --pixels, true);
        }
        p.drawText(r.adjusted(8, 15, -8, -15), Qt::AlignCenter | Qt::TextWordWrap, title_.toUpper());
    } else {
        drawCover(p, r, cover_);
    }
    if (hover || !boost_status_.isEmpty()) {
        QLinearGradient shade(r.topLeft(), r.bottomLeft());
        shade.setColorAt(0, QColor(0, 6, 16, 130));
        shade.setColorAt(.3, Qt::transparent);
        shade.setColorAt(.57, Qt::transparent);
        shade.setColorAt(1, QColor(3, 8, 17, 236));
        p.fillRect(r, shade);
        setFontSize(p, large_ ? 19 : 14, true);
        p.setPen(Qt::white);
        const QString label = boost_status_.isEmpty() ? tr("Boost game") : boost_status_;
        if (p.fontMetrics().horizontalAdvance(label) + 30 > width()) setFontSize(p, 12, true);
        const int x = (width() - p.fontMetrics().horizontalAdvance(label) - 26) / 2;
        const int y = int(r.bottom()) - (large_ ? 38 : 22);
        p.drawText(QRect(x, y - 16, width() - x, 32), Qt::AlignLeft | Qt::AlignVCenter, label);
        symbol(Glyph::Arrow).paint(&p, width() - x - 21, y - 10, 21, 21);
    } else if (!large_ && pinned_) {
        symbol(Glyph::Gamepad).paint(&p, width() - 30, 7, 22, 22);
    }
    p.restore();
    p.setBrush(Qt::NoBrush);
    p.setPen(hover || !boost_status_.isEmpty() ? QPen(QColor("#00d7ff"), 2) : QPen(QColor(97, 146, 213, 66), 1));
    p.drawRoundedRect(r, 6, 6);
    setFontSize(p, large_ ? 15 : 13);
    p.setPen(hover ? Qt::white : QColor("#c4cce0"));
    p.drawText(QRect(0, height() - labelHeight, width(), labelHeight), Qt::AlignCenter,
               p.fontMetrics().elidedText(title_, Qt::ElideRight, width() - 3));
}

}  // namespace gearup::gui
