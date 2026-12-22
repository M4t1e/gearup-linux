#include "main_window.hpp"

#include "http_oauth.hpp"
#include "json.hpp"
#include "proto.hpp"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QUrl>

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace gearup::gui {

namespace {

QIcon themed_icon(const QString& primary, const QString& fallback = {}) {
    QIcon ic = QIcon::fromTheme(primary);
    if (!ic.isNull()) return ic;
    if (!fallback.isEmpty()) {
        ic = QIcon::fromTheme(fallback);
        if (!ic.isNull()) return ic;
    }
    return {};
}

void update_session_fields(SavedSession& s, const JsonValue& j, const std::string& uid) {
    if (!uid.empty()) s.phone_uid = uid;
    if (auto* v = j.find("token"); v && !v->as_string().empty()) s.token = v->as_string();
    if (auto* v = j.find("password"); v && !v->as_string().empty()) s.password = v->as_string();
    if (auto* v = j.find("channel"); v && !v->as_string().empty()) s.channel = v->as_string();
    if (auto* v = j.find("nickname"); v && !v->as_string().empty()) s.nickname = v->as_string();
    if (auto* v = j.find("email"); v && !v->as_string().empty()) s.email = v->as_string();
    if (auto* v = j.find("vip")) s.vip = v->as_int(s.vip);
    if (auto* v = j.find("expire_time")) s.expire_time = v->as_int(s.expire_time);
}

SavedSession deviceOnly(const SavedSession& session) {
    SavedSession device;
    device.mac_uid = session.mac_uid;
    device.machine_id = session.machine_id;
    return device;
}

std::string endpoint(const RelayNode& node) {
    return node.ip + ":" + std::to_string(node.port);
}

bool ensure_auth_in_worker(ControlClient& ctrl, SavedSession& sess, std::string* err) {
    if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, err)) {
        return false;
    }
    auto resp = ctrl.auth_init(sess, err);
    if (!resp) return false;
    int res = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
    if (res != 0 && res != 200) {
        if (err) *err = MainWindow::tr("Authentication rejected (result=%1). Sign in again.").arg(res).toStdString();
        return false;
    }
    if (!sess.phone_uid.empty()) update_session_fields(sess, *resp, sess.phone_uid);
    return true;
}

}  // namespace

MainWindow::MainWindow(bool smoke_test, QWidget* parent) : QMainWindow(parent), smoke_test_(smoke_test) {
    setWindowTitle("GearUP Linux");
    resize(1000, 688);
    setMinimumSize(920, 650);
    workers_.setMaxThreadCount(5);
    art_cache_ = new ArtCache(this);
    connect(art_cache_, &ArtCache::artReady, this, &MainWindow::onArtReady);
    setLanguage(QLocale().language() == QLocale::Russian ? "ru" : "en");
    setupUi();
    if (!smoke_test_) {
        session_ = SavedSession::load_or_init();
        loadUiPrefs();
        steam_.refresh();
        setupTray();
        connect(&ping_timer_, &QTimer::timeout, this, &MainWindow::onPingTimerTick);
        ping_timer_.start(2000);
    }
    refreshAccountHeader();
    loadCatalog();
    appendLog(
        QString("GearUP Linux  ·  Qt %1  ·  v%2").arg(qVersion()).arg(ControlClient::default_client_version()));
    if (!smoke_test_) onRefreshGames();
}

MainWindow::~MainWindow() {
    qApp->removeEventFilter(this);
    shutting_down_ = true;
    ++login_req_;
    ping_timer_.stop();
    stopBoostProcess(true);
    workers_.clear();
    workers_.waitForDone();
}

bool MainWindow::loggedIn() const {
    return !session_.phone_uid.empty() && !session_.token.empty();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    saveUiPrefs();
    if (!smoke_test_ && !really_quit_ && tray_on_close_ && tray_icon_ && tray_icon_->isVisible() &&
        (boost_active_ || boost_starting_)) {
        hide();
        if (!tray_notified_) {
            tray_notified_ = true;
            tray_icon_->showMessage(
                "GearUP Linux",
                tr("GearUP is running in the tray. Right-click its icon to stop boosting or quit."),
                QSystemTrayIcon::Information, 3500);
        }
        event->ignore();
        return;
    }

    if (boost_proc_ && boost_proc_->state() != QProcess::NotRunning) {
        appendLog(tr("[ui] Stopping the session and removing network rules…"));
        stopBoostProcess(true);
    }
    shutting_down_ = true;
    ++login_req_;
    ++active_zone_req_;
    ++active_node_req_;
    ++catalog_req_;
    pending_auto_boost_ = false;
    ping_timer_.stop();

    if (tray_icon_) tray_icon_->hide();
    event->accept();
}

void MainWindow::runInBackground(std::function<void()> fn) {
    if (smoke_test_) return;
    workers_.start([this, fn = std::move(fn)] {
        if (!shutting_down_) fn();
    });
}

QString MainWindow::findCompanionBinary(const QString& name) {
    QString beside = QDir(QCoreApplication::applicationDirPath()).filePath(name);
    if (QFileInfo::exists(beside) && QFileInfo(beside).isExecutable()) {
        return beside;
    }
    return QStandardPaths::findExecutable(name);
}

QString MainWindow::findHelperScript(const QString& name) {
    QDir appDir(QCoreApplication::applicationDirPath());
    const QStringList candidates = {
        appDir.filePath("../scripts/" + name),
        appDir.filePath("../share/gearup-linux/" + name),
        appDir.filePath("scripts/" + name),
        QDir::home().filePath(".local/share/gearup-linux/" + name),
        QString("/usr/local/share/gearup-linux/") + name,
    };
    for (const QString& c : candidates) {
        QFileInfo fi(c);
        if (fi.exists() && fi.isExecutable()) {
            return fi.canonicalFilePath();
        }
    }
    return {};
}

QString MainWindow::uiPrefsPath() {
    std::filesystem::path p(SavedSession::default_path());
    return QString::fromStdString((p.parent_path() / "ui.json").string());
}

QString MainWindow::activeRoutesPath() {
    std::filesystem::path p(SavedSession::default_path());
    return QString::fromStdString((p.parent_path() / "active_routes.txt").string());
}

QString MainWindow::formatBytes(uint64_t bytes) {
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        return QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0), 'f', 2) + " GiB";
    }
    if (bytes >= 1024ULL * 1024ULL) {
        return QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 1) + " MiB";
    }
    if (bytes >= 1024ULL) {
        return QString::number(static_cast<double>(bytes) / 1024.0, 'f', 1) + " KiB";
    }
    return QString::number(bytes) + " B";
}

QString MainWindow::formatRate(double bytesPerSec) {
    if (bytesPerSec >= 1024.0 * 1024.0) {
        return QString::number(bytesPerSec / (1024.0 * 1024.0), 'f', 2) + " MiB/s";
    }
    if (bytesPerSec >= 1024.0) {
        return QString::number(bytesPerSec / 1024.0, 'f', 1) + " KiB/s";
    }
    return QString::number(static_cast<int>(bytesPerSec)) + " B/s";
}

const GameEntry* MainWindow::findGameByGid(const std::string& gid) const {
    for (const auto& g : all_games_) {
        if (g.gid == gid) return &g;
    }
    return nullptr;
}

const RelayNode* MainWindow::currentSelectedNode() const {
    int comboIdx = node_combo_ ? node_combo_->currentIndex() : -1;
    if (comboIdx < 0 || static_cast<std::size_t>(comboIdx) >= filtered_node_indices_.size()) {
        return nullptr;
    }
    int realIdx = filtered_node_indices_[static_cast<std::size_t>(comboIdx)];
    if (realIdx < 0 || static_cast<std::size_t>(realIdx) >= current_nodes_.size()) {
        return nullptr;
    }
    return &current_nodes_[static_cast<std::size_t>(realIdx)];
}

QString MainWindow::currentRoutingModeKey() const {
    if (!mode_combo_) return "routes";
    return mode_combo_->currentData().toString();
}

void MainWindow::setupTray() {
    if (!QSystemTrayIcon::isSystemTrayAvailable()) return;
    tray_icon_ = new QSystemTrayIcon(QApplication::windowIcon(), this);
    tray_icon_->setToolTip(tr("GearUP Linux — Disconnected"));

    auto* menu = new QMenu(this);
    tray_show_action_ = menu->addAction(themed_icon("window-restore"), tr("Show GearUP Linux"));
    connect(tray_show_action_, &QAction::triggered, this, [this]() {
        showNormal();
        raise();
        activateWindow();
    });
    tray_stop_action_ = menu->addAction(themed_icon("media-playback-stop"), tr("Stop boosting"));
    tray_stop_action_->setEnabled(false);
    connect(tray_stop_action_, &QAction::triggered, this, [this]() {
        if (boost_proc_ && boost_proc_->state() != QProcess::NotRunning) {
            stopBoostProcess(false);
        }
    });
    menu->addSeparator();
    tray_quit_action_ = menu->addAction(themed_icon("application-exit"), tr("Quit"));
    connect(tray_quit_action_, &QAction::triggered, this, &MainWindow::onQuitFromTray);

    tray_icon_->setContextMenu(menu);
    connect(tray_icon_, &QSystemTrayIcon::activated, this, &MainWindow::onTrayActivated);
    tray_icon_->show();
}

void MainWindow::loadUiPrefs() {
    std::ifstream ifs(uiPrefsPath().toStdString());
    if (!ifs) return;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    auto j = JsonValue::parse(ss.str());
    if (!j || !j->is_object()) return;
    if (auto* v = j->find("language")) setLanguage(QString::fromStdString(v->as_string()));
    if (auto* v = j->find("last_gid")) selected_gid_ = v->as_string();
    if (auto* v = j->find("last_sid")) selected_sid_ = v->as_string();
    if (auto* v = j->find("routing_mode")) {
        std::string m = v->as_string();
        if (m == "routes" || m == "global" || m == "cgroup") routing_mode_ = m;
    }
    auto readMap = [&](const char* key, auto& map) {
        if (const auto* obj = j->find(key); obj && obj->is_object())
            for (const auto& [gid, val] : obj->as_object())
                map.insert(QString::fromStdString(gid), QString::fromStdString(val.as_string()));
    };
    if (const auto* v = j->find("quick_boost")) quick_boost_ = v->as_bool(true);
    if (const auto* v = j->find("tray_on_close")) tray_on_close_ = v->as_bool(true);
    if (const auto* remember = j->find("remember_region")) remember_region_ = remember->as_bool(true);
    readMap("regions", game_regions_);
    readMap("launchers", launcher_paths_);
    readMap("game_processes", game_process_names_);
    const auto last = QString::fromStdString(selected_gid_);
    if (!last.isEmpty()) {
        if (!selected_sid_.empty() && !game_regions_.contains(last))
            game_regions_[last] = QString::fromStdString(selected_sid_);
        if (auto* v = j->find("custom_game"); v && !launcher_paths_.contains(last))
            launcher_paths_[last] = QString::fromStdString(v->as_string());
    }
    if (auto* fav = j->find("favorites"); fav && fav->is_array()) {
        favorite_gids_.clear();
        for (const auto& item : fav->as_array()) {
            std::string g = item.as_string();
            if (!g.empty() &&
                std::find(favorite_gids_.begin(), favorite_gids_.end(), g) == favorite_gids_.end()) {
                favorite_gids_.push_back(std::move(g));
            }
        }
    }

    int modeIdx = mode_combo_->findData(QString::fromStdString(routing_mode_));
    if (modeIdx >= 0) {
        mode_combo_->blockSignals(true);
        mode_combo_->setCurrentIndex(modeIdx);
        mode_combo_->blockSignals(false);
    }
}

void MainWindow::saveUiPrefs() const {
    if (smoke_test_) return;
    std::filesystem::path p(uiPrefsPath().toStdString());
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    JsonValue j = JsonValue::object();
    j["language"] = language_.toStdString();
    j["quick_boost"] = quick_boost_;
    j["tray_on_close"] = tray_on_close_;
    j["remember_region"] = remember_region_;
    j["last_gid"] = selected_gid_;
    j["last_sid"] = remember_region_ ? selected_sid_ : "";
    j["routing_mode"] = routing_mode_;
    auto writeMap = [&](const char* key, const auto& map) {
        j[key] = JsonValue::object();
        for (auto it = map.begin(); it != map.end(); ++it)
            j[key][it.key().toStdString()] = it.value().toStdString();
    };
    writeMap("regions", game_regions_);
    writeMap("launchers", launcher_paths_);
    writeMap("game_processes", game_process_names_);
    JsonValue::Array favs;
    for (const auto& g : favorite_gids_) favs.emplace_back(g);
    j["favorites"] = std::move(favs);
    QSaveFile file(uiPrefsPath());
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QByteArray::fromStdString(j.dump(2)));
        file.commit();
    }
}

void MainWindow::appendLog(const QString& line) {
    QString ts = QDateTime::currentDateTime().toString("HH:mm:ss");
    log_view_->appendPlainText(QString("[%1] %2").arg(ts, line));
}

void MainWindow::onTestHandshake() {
    test_conn_btn_->setEnabled(false);
    appendLog(tr("[test] Checking the connection to glg.booster.gearupportal.com:8764…"));
    SavedSession snap = session_;
    runInBackground([this, snap]() {
        ControlClient ctrl;
        std::string err;
        bool ok = ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10,
                                             &err);
        QString msg;
        if (!ok) {
            msg = tr("[test] Handshake failed: %1").arg(QString::fromStdString(err));
        } else {
            auto r = ctrl.auth_init(snap, &err, /*force_guest=*/true);
            if (!r) {
                msg = tr("[test] Handshake succeeded, AuthInit(95537) failed: %1")
                          .arg(QString::fromStdString(err));
            } else {
                int code = r->find("result") ? static_cast<int>(r->find("result")->as_int(-1)) : -1;
                QString reg =
                    r->find("ip_region") ? QString::fromStdString(r->find("ip_region")->as_string()) : "?";
                msg = tr("[test] Handshake OK, AuthInit(95537) result=%1 (region %2, version %3).")
                          .arg(code)
                          .arg(reg)
                          .arg(ctrl.client_version());
            }
        }
        QMetaObject::invokeMethod(
            this,
            [this, msg]() {
                appendLog(msg);
                test_conn_btn_->setEnabled(true);
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::onShowLoginPage() {
    pending_auto_boost_ = false;
    oauth_status_label_->clear();
    email_code_edit_->clear();
    login_->adjustSize();
    email_edit_->setFocus();
    login_->open();
}

void MainWindow::finishLoginInWorker(uint64_t request, const std::string& uid, const std::string& code,
                                     SavedSession device) {
    if (request != login_req_) return;
    std::string err;
    ControlClient ctrl;
    if (ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, &err)) {
        if (request != login_req_) return;
        if (const auto response = ctrl.login_authcode(uid, code, device, &err)) {
            const int result = response->find("result") ? int(response->find("result")->as_int(-1)) : -1;
            if (result == 0 || result == 200) {
                update_session_fields(device, *response, uid);
                if (auto auth = ctrl.auth_init(device)) update_session_fields(device, *auth, uid);
            } else {
                err = tr("The server rejected sign-in (code %1).").arg(result).toStdString();
            }
        }
    }
    QMetaObject::invokeMethod(
        this,
        [this, request, device, err] {
            if (request != login_req_) return;
            email_login_btn_->setEnabled(true);
            oauth_cancel_btn_->hide();
            if (device.phone_uid.empty() || device.token.empty()) {
                const auto reason = err.empty() ? tr("The server did not confirm sign-in.")
                                                : QString::fromStdString(err).section('{', 0, 0).left(180);
                oauth_status_label_->setText(reason);
                appendLog("[login] " + reason);
                return;
            }
            loginSucceeded(device);
        },
        Qt::QueuedConnection);
}

void MainWindow::loginSucceeded(const SavedSession& session) {
    ++login_req_;
    if (!smoke_test_ && !session.save()) {
        oauth_status_label_->setText(tr("Could not save the session. Check permissions for the settings folder."));
        return;
    }
    resetGameSelection();
    session_ = session;
    oauth_cancel_btn_->hide();
    oauth_url_edit_->hide();
    oauth_url_edit_->clear();
    email_login_btn_->setEnabled(true);
    email_send_btn_->setEnabled(true);
    login_->accept();
    refreshAccountHeader();
    appendLog(tr("[login] Signed in."));
    auto gid = pending_login_gid_;
    pending_login_gid_.clear();
    // Do not start a second account refresh while requesting the game's regions.
    catalog_refresh_btn_->setEnabled(true);
    setUiText(catalog_status_, "");
    if (!gid.isEmpty()) onSelectGameByGid(gid, pending_login_boost_);
    if (gid.isEmpty() || !catalog_loaded_) onRefreshGames();
}

void MainWindow::onOAuthProvider(const QString& provider) {
    const auto request = ++login_req_;
    email_login_btn_->setEnabled(true);
    email_send_btn_->setEnabled(true);

    oauth_status_label_->setText(tr("Getting a sign-in link…"));
    oauth_cancel_btn_->setVisible(true);
    oauth_url_edit_->setVisible(false);
    appendLog(tr("[oauth] Requesting a sign-in link for %1…").arg(provider));

    std::string prov = provider.toStdString();
    runInBackground([this, prov, request, device = deviceOnly(session_)]() {
        std::string err;
        auto urls = oauth::fetch_oauth_urls(&err);
        if (!urls || request != login_req_.load()) {
            QMetaObject::invokeMethod(
                this,
                [this, request, err]() {
                    if (request != login_req_.load()) return;
                    oauth_status_label_->setText(tr("OAuth error: ") + QString::fromStdString(err));
                    appendLog("[oauth] FAIL: " + QString::fromStdString(err));
                    oauth_cancel_btn_->setVisible(false);
                },
                Qt::QueuedConnection);
            return;
        }

        auto it = urls->provider_urls.find(prov);
        if (it == urls->provider_urls.end()) {
            QMetaObject::invokeMethod(
                this,
                [this, request, prov]() {
                    if (request != login_req_.load()) return;
                    oauth_status_label_->setText(tr("Provider unavailable: ") + QString::fromStdString(prov));
                    oauth_cancel_btn_->setVisible(false);
                },
                Qt::QueuedConnection);
            return;
        }

        std::string url = it->second;
        QMetaObject::invokeMethod(
            this,
            [this, request, url]() {
                if (request != login_req_.load()) return;
                QString qurl = QString::fromStdString(url);
                oauth_url_edit_->setText(qurl);
                oauth_url_edit_->setVisible(true);
                appendLog(tr("[oauth] Opening your browser…"));
                const bool opened = QDesktopServices::openUrl(QUrl(qurl));
                oauth_status_label_->setText(opened ? tr("Finish signing in through your browser.")
                                                    : tr("Copy the link and open it in your browser."));
            },
            Qt::QueuedConnection);

        oauth::OAuthStatus done;
        for (int i = 0; i < 150 && request == login_req_.load() && !shutting_down_.load(); ++i) {
            auto st = oauth::poll_oauth_status(urls->token);
            if (st && st->completed) {
                done = *st;
                break;
            }
            for (int ms = 0; ms < 20 && request == login_req_.load() && !shutting_down_.load(); ++ms) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }

        if (request != login_req_.load() || shutting_down_.load()) return;
        if (!done.completed) {
            QMetaObject::invokeMethod(
                this,
                [this, request]() {
                    if (request != login_req_.load()) return;
                    oauth_status_label_->setText(tr("Sign-in timed out."));
                    oauth_cancel_btn_->setVisible(false);
                    appendLog(tr("[oauth] Sign-in timed out."));
                },
                Qt::QueuedConnection);
            return;
        }

        finishLoginInWorker(request, done.mobile, done.mcode, device);
    });
}

void MainWindow::onCancelOAuth() {
    ++login_req_;
    email_login_btn_->setEnabled(true);
    email_send_btn_->setEnabled(true);
    oauth_url_edit_->clear();
    oauth_status_label_->setText(tr("Sign-in canceled."));
    oauth_cancel_btn_->setVisible(false);
    oauth_url_edit_->setVisible(false);
}

void MainWindow::onSendEmailCode() {
    QString email = email_edit_->text().trimmed();
    if (email.isEmpty()) {
        oauth_status_label_->setText(tr("Enter your email address."));
        return;
    }
    onCancelOAuth();
    const auto request = login_req_.load();
    oauth_status_label_->setText(tr("Sending code…"));
    email_send_btn_->setEnabled(false);
    std::string email_s = email.toStdString();
    runInBackground([this, request, email_s]() {
        std::string err;
        bool ok = oauth::send_email_code(email_s, &err);
        QMetaObject::invokeMethod(
            this,
            [this, request, ok, err]() {
                if (request != login_req_.load()) return;
                email_send_btn_->setEnabled(true);
                if (ok) {
                    oauth_status_label_->setText(tr("Check your email and enter the code below."));
                    appendLog(tr("[email] Verification code sent."));
                } else {
                    oauth_status_label_->setText(tr("Could not send the code: ") + QString::fromStdString(err));
                    appendLog("[email] FAIL: " + QString::fromStdString(err));
                }
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::onVerifyEmailCode() {
    QString email = email_edit_->text().trimmed();
    QString code = email_code_edit_->text().trimmed();
    if (email.isEmpty() || code.isEmpty()) {
        oauth_status_label_->setText(tr("Enter your email and code."));
        return;
    }
    onCancelOAuth();
    const auto request = login_req_.load();
    oauth_status_label_->setText(tr("Checking code…"));
    email_login_btn_->setEnabled(false);
    std::string email_s = email.toStdString();
    std::string code_s = code.toStdString();

    runInBackground([this, request, email_s, code_s, device = deviceOnly(session_)]() {
        std::string err;
        auto vr = oauth::verify_email_code(email_s, code_s, &err);
        if (!vr.ok) {
            std::string msg = err.empty() ? vr.message : err;
            QMetaObject::invokeMethod(
                this,
                [this, request, msg]() {
                    if (request != login_req_.load()) return;
                    email_login_btn_->setEnabled(true);
                    oauth_status_label_->setText(tr("Invalid code: ") + QString::fromStdString(msg));
                },
                Qt::QueuedConnection);
            return;
        }

        finishLoginInWorker(request, vr.mobile, vr.mcode, device);
    });
}

void MainWindow::resetGameSelection() {
    ++active_zone_req_;
    ++catalog_req_;
    pending_auto_boost_ = false;
    current_zones_.clear();
    zone_combo_->clear();
    resetNodes();
    nav_boost_->hide();
    onNavTabChanged(0);
}

void MainWindow::onLogout() {
    if (boost_active_ || boost_starting_) return;
    ++login_req_;
    resetGameSelection();
    pending_login_gid_.clear();
    session_ = deviceOnly(session_);
    if (!smoke_test_ && !session_.save())
        QMessageBox::warning(this, "GearUP Linux", tr("Could not remove the saved session from disk."));
    email_edit_->clear();
    email_code_edit_->clear();
    refreshAccountHeader();
    catalog_refresh_btn_->setEnabled(true);
    setUiText(catalog_status_, "");
    appendLog(tr("[auth] Signed out."));
}

void MainWindow::onRefreshGames() {
    if (catalog_req_ > 0 && !smoke_test_) steam_.refresh();
    const auto request = ++catalog_req_;
    catalog_refresh_btn_->setEnabled(false);
    setUiText(catalog_status_, QT_TR_NOOP("Refreshing the catalog…"));
    appendLog(tr("[games] Requesting the game catalog…"));
    // While another request owns the account session, fetch public catalog data as a guest.
    const auto profile = nav_boost_->isHidden() && !login_->isVisible() ? session_ : deviceOnly(session_);
    runInBackground([this, request, snap = profile]() mutable {
        ControlClient ctrl;
        std::string err;
        auto games = ensure_auth_in_worker(ctrl, snap, &err) ? ctrl.get_game_list(&err) : std::nullopt;
        QMetaObject::invokeMethod(
            this,
            [this, request, snap, games = std::move(games), region = ctrl.ip_region(), err]() mutable {
                if (request != catalog_req_) return;
                catalog_refresh_btn_->setEnabled(true);
                if (!games || games->empty()) {
                    setUiText(catalog_status_,
                              catalog_loaded_ ? QT_TR_NOOP("Could not refresh. Showing the saved catalog.")
                                              : QT_TR_NOOP("Catalog unavailable. Try refreshing."));
                    appendLog("[games] " + QString::fromStdString(err).left(360));
                    return;
                }
                if (loggedIn() && snap.phone_uid == session_.phone_uid && !boost_active_ && !boost_starting_ &&
                    nav_boost_->isHidden()) {
                    session_ = snap;
                    session_.save();
                    refreshAccountHeader();
                }
                current_ip_region_ = region;
                setUiText(catalog_status_, "");
                all_games_ = std::move(*games);
                catalog_loaded_ = true;
                saveCatalog();
                appendLog(tr("[games] Games loaded: %1").arg(all_games_.size()));
                rebuildMyGamesGrid();
                onCatalogFilterChanged();
                updateSuggestions();
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::resetNodes() {
    ++active_node_req_;
    current_nodes_.clear();
    filtered_node_indices_.clear();
    measured_node_rtt_.clear();
    current_vpn_cidrs_.clear();
    current_bypass_cidrs_.clear();
    current_game_ping_ip_.clear();
    current_game_ping_port_ = 0;
    probing_ = false;
    node_combo_->setPlaceholderText({});
    node_combo_->clear();
    QSignalBlocker block(node_filter_edit_);
    node_filter_edit_->clear();
    node_filter_edit_->setEnabled(false);
    setUiText(probe_ping_btn_, QT_TR_NOOP("Check ping"));
    probe_ping_btn_->setEnabled(false);
    boost_btn_->setEnabled(false);
    relay_ping_ms_.reset();
    ping_graph_->clearSamples();
    refreshPingLabels();
    updateRouteSummaryLabel();
}

void MainWindow::updateRouteSummaryLabel() {
    const auto mode = currentRoutingModeKey();
    if (mode == "routes") {
        if (!current_nodes_.empty() && current_vpn_cidrs_.empty())
            route_summary_lbl_->setText(tr("No game routes available. Try another mode."));
        else
            route_summary_lbl_->setText(tr("GearUP automatically routes traffic to the game servers."));
    } else if (mode == "global") {
        route_summary_lbl_->setText(
            tr("External IPv4 traffic from your apps goes through GearUP. IPv6 is blocked."));
    } else
        route_summary_lbl_->setText(
            tr("Only games launched via GearUP or gearup-run are routed. IPv6 is blocked for them."));
    net_diag_lbl_->setText(
        tr("Mode %1  ·  %2 subnets  ·  %3 exclusions  ·  Region %4  ·  Server %5")
            .arg(mode)
            .arg(current_vpn_cidrs_.size())
            .arg(current_bypass_cidrs_.size())
            .arg(QString::fromStdString(current_ip_region_), QString::fromStdString(current_game_ping_ip_)));
}

void MainWindow::onSelectGameByGid(const QString& gid, bool auto_boost) {
    suggestions_->hide();
    if (boost_active_ || boost_starting_) {
        onNavTabChanged(2);
        if (gid.toStdString() != selected_gid_) {
            setUiText(hero_status_pill_, QT_TR_NOOP("Disconnect the current game first"));
            QTimer::singleShot(3200, this, [this] {
                if (boost_active_ && !stopping_) updateActivityStatus();
            });
        }
        return;
    }
    auto* game = findGameByGid(gid.toStdString());
    if (!game) return;
    if (!loggedIn()) {
        pending_login_gid_ = gid;
        pending_login_boost_ = auto_boost;
        onShowLoginPage();
        return;
    }
    selected_gid_ = game->gid;
    selected_game_name_ = game->name;
    selected_sid_.clear();
    current_zones_.clear();
    steam_id_ = game->type == "client" ? steam_.appId(QString::fromStdString(game->name)) : QString();
    custom_game_edit_->setText(launcher_paths_.value(gid));
    updateLauncherHint();
    if (std::find(favorite_gids_.begin(), favorite_gids_.end(), selected_gid_) == favorite_gids_.end())
        setFavorite(gid, true);
    refreshHeroBanner();
    nav_boost_->show();
    onNavTabChanged(2);
    pending_auto_boost_ = auto_boost && quick_boost_;
    resetNodes();
    setUiText(hero_status_pill_, QT_TR_NOOP("Loading regions…"));
    zone_combo_->clear();
    addUiItem(zone_combo_, QT_TR_NOOP("Loading…"));
    zone_combo_->setEnabled(false);
    refresh_nodes_btn_->setEnabled(false);
    const auto request = ++active_zone_req_;
    runInBackground([this, request, snap = session_, id = selected_gid_]() mutable {
        ControlClient ctrl;
        std::string err;
        auto zones = ensure_auth_in_worker(ctrl, snap, &err) ? ctrl.get_game_zones(id, &err) : std::nullopt;
        QMetaObject::invokeMethod(
            this,
            [this, request, zones = std::move(zones), err, snap]() mutable {
                if (request != active_zone_req_) return;
                if (zones) std::erase_if(*zones, [](const GameZone& z) { return z.sid.empty(); });
                if (!zones || zones->empty()) {
                    pending_auto_boost_ = false;
                    refresh_nodes_btn_->setEnabled(true);
                    zone_combo_->clear();
                    addUiItem(zone_combo_, QT_TR_NOOP("Region unavailable"));
                    setUiText(hero_status_pill_,
                        QT_TR_NOOP("Could not load regions. Refresh the list or sign in again."));
                    appendLog("[zones] " + QString::fromStdString(err).left(360));
                    return;
                }
                session_ = snap;
                session_.save();
                refreshAccountHeader();
                displayZones(std::move(*zones));
            },
            Qt::QueuedConnection);
    });
}

QString MainWindow::zoneLabel(const GameZone& z) const {
    QString name = QString::fromStdString(z.zone_name);
    if (!z.server_name.empty() && z.server_name != z.zone_name) {
        if (!name.isEmpty()) name += " — ";
        name += QString::fromStdString(z.server_name);
    }
    if (name.isEmpty()) name = QString::fromStdString(z.sid);
    if (z.is_auto) name += tr(" (auto)");
    return name;
}

void MainWindow::displayZones(std::vector<GameZone> zones) {
    current_zones_ = std::move(zones);
    const auto saved = remember_region_ ? game_regions_.value(QString::fromStdString(selected_gid_)).toStdString()
                                        : std::string();
    const auto* game = findGameByGid(selected_gid_);
    int choice = 0;
    bool restored = false;
    {
        QSignalBlocker blocker(zone_combo_);
        zone_combo_->clear();
        for (const auto& z : current_zones_) {
            zone_combo_->addItem(zoneLabel(z), QString::fromStdString(z.sid));
            if (z.sid == saved) {
                choice = zone_combo_->count() - 1;
                restored = true;
            } else if (!restored && (z.is_auto || (game && z.sid == game->default_sid)))
                choice = zone_combo_->count() - 1;
        }
        zone_combo_->setCurrentIndex(choice);
    }
    zone_combo_->setEnabled(true);
    refresh_nodes_btn_->setEnabled(true);
    if (pending_auto_boost_ && current_zones_.size() > 1 && !restored) {
        setUiText(hero_status_pill_, QT_TR_NOOP("Select a game region"));
        showRegions(choice);
    } else
        onZoneChanged(choice);
}

void MainWindow::onZoneChanged(int index) {
    if (index < 0 || index >= int(current_zones_.size()) || boost_starting_ || boost_active_) return;
    selected_sid_ = current_zones_[index].sid;
    if (remember_region_)
        game_regions_[QString::fromStdString(selected_gid_)] = QString::fromStdString(selected_sid_);
    saveUiPrefs();
    onRefreshNodes();
}

void MainWindow::onRoutingModeChanged(int) {
    routing_mode_ = currentRoutingModeKey().toStdString();
    updateLauncherHint();
    pending_auto_boost_ = false;
    updateRouteSummaryLabel();
    saveUiPrefs();
}

void MainWindow::onRefreshNodes() {
    if (selected_gid_.empty() || selected_sid_.empty() || boost_active_ || boost_starting_) return;
    resetNodes();
    refresh_nodes_btn_->setEnabled(false);
    setUiText(hero_status_pill_, QT_TR_NOOP("Loading routes…"));
    addUiItem(node_combo_, QT_TR_NOOP("Loading relays…"));
    const auto request = active_node_req_.load();
    runInBackground([this, request, snap = session_, gid = selected_gid_, sid = selected_sid_]() mutable {
        ControlClient ctrl;
        std::string err;
        auto result = ensure_auth_in_worker(ctrl, snap, &err)
                          ? ctrl.get_acc_nodes(snap.phone_uid, gid, sid, "", &err, true)
                          : std::nullopt;
        QMetaObject::invokeMethod(
            this,
            [this, request, result = std::move(result), snap, region = ctrl.ip_region(), err]() mutable {
                if (request != active_node_req_) return;
                refresh_nodes_btn_->setEnabled(true);
                if (!result || result->nodes.empty()) {
                    pending_auto_boost_ = false;
                    node_combo_->clear();
                    addUiItem(node_combo_, QT_TR_NOOP("Relays unavailable"));
                    setUiText(hero_status_pill_, QT_TR_NOOP("No relays available. Try another region."));
                    appendLog("[nodes] " + QString::fromStdString(err).left(360));
                    return;
                }
                session_ = snap;
                if (!session_.save()) {
                    pending_auto_boost_ = false;
                    setUiText(hero_status_pill_, QT_TR_NOOP("Could not save the session. Check your settings."));
                    return;
                }
                current_ip_region_ = region;
                current_nodes_ = std::move(result->nodes);
                current_vpn_cidrs_ = std::move(result->vpn_cidrs);
                current_bypass_cidrs_ = std::move(result->bypass_cidrs);
                current_game_ping_ip_ = std::move(result->game_ping_ip);
                current_game_ping_port_ = result->game_ping_port;
                auto local = [&](const RelayNode& n) {
                    return !region.empty() && n.ingress_name.ends_with(", " + region);
                };
                std::stable_sort(current_nodes_.begin(), current_nodes_.end(),
                                 [&](const auto& a, const auto& b) { return local(a) > local(b); });
                appendLog(tr("[nodes] %1 relays, %2 game subnets")
                              .arg(current_nodes_.size())
                              .arg(current_vpn_cidrs_.size()));
                updateRouteSummaryLabel();
                node_filter_edit_->setEnabled(true);
                repopulateNodeCombo(false);
                onProbeNodesPing();
            },
            Qt::QueuedConnection);
    });
}

QString MainWindow::nodeLabel(const RelayNode& n, bool automatic) const {
    const auto name = QString::fromStdString(n.name.empty() ? n.ip : n.name);
    const auto it = measured_node_rtt_.find(endpoint(n));
    if (automatic) {
        auto text = tr("Auto  ·  ") + name;
        if (it != measured_node_rtt_.end() && it->second >= 0)
            text += tr("  ~%1 ms").arg(it->second + std::max<int64_t>(0, n.rtt));
        return text;
    }
    QString text = name;
    if (!n.location.empty()) text += "  ·  " + QString::fromStdString(n.location);
    if (it != measured_node_rtt_.end())
        text += it->second < 0 ? tr("  ·  no reply")
                               : tr("  ·  ~%1 ms").arg(it->second + std::max<int64_t>(0, n.rtt));
    else if (n.rtt >= 0)
        text += tr("  ·  route %1 ms").arg(n.rtt);
    return text;
}

void MainWindow::repopulateNodeCombo(bool startMonitor) {
    if (boost_starting_ || boost_active_) return;
    const int old = node_combo_->currentData().toInt();
    const bool automatic = !node_combo_->currentData().isValid() || old < 0;
    QSignalBlocker blocker(node_combo_);
    node_combo_->clear();
    filtered_node_indices_.clear();
    const auto query = node_filter_edit_->text().trimmed();
    int best = -1;
    int64_t bestTime = INT64_MAX;
    for (int i = 0; i < int(current_nodes_.size()); ++i) {
        const auto& n = current_nodes_[i];
        if (!query.isEmpty() && !QString::fromStdString(n.name + " " + n.ip + " " + n.location + " " +
                                                        n.ingress_name + " " + n.egress_name)
                                     .contains(query, Qt::CaseInsensitive))
            continue;
        const auto it = measured_node_rtt_.find(endpoint(n));
        if (it != measured_node_rtt_.end() && it->second >= 0) {
            auto time = it->second + std::max<int64_t>(0, n.rtt);
            if (time < bestTime) {
                best = i;
                bestTime = time;
            }
        }
        filtered_node_indices_.push_back(i);
    }
    if (query.isEmpty() && !filtered_node_indices_.empty()) {
        if (best < 0) best = filtered_node_indices_.front();
        node_combo_->addItem(nodeLabel(current_nodes_[best], true), -1);
        filtered_node_indices_.insert(filtered_node_indices_.begin(), best);
    }
    for (int row = node_combo_->count(); row < int(filtered_node_indices_.size()); ++row) {
        int i = filtered_node_indices_[row];
        const auto& n = current_nodes_[i];
        node_combo_->addItem(nodeLabel(n, false), i);
        node_combo_->setItemData(row, QString("%1:%2").arg(QString::fromStdString(n.ip)).arg(n.port),
                                 Qt::ToolTipRole);
    }
    node_combo_->setPlaceholderText(filtered_node_indices_.empty() ? tr("No matches") : "");
    // A placeholder leaves QComboBox at -1 even after it receives new entries.
    if (node_combo_->count())
        node_combo_->setCurrentIndex(automatic ? 0 : std::max(0, node_combo_->findData(old)));
    if (startMonitor) onNodeSelectionChanged(node_combo_->currentIndex());
}

void MainWindow::onNodeFilterChanged(const QString&) {
    pending_auto_boost_ = false;
    repopulateNodeCombo();
}

void MainWindow::onNodeSelectionChanged(int index) {
    if (boost_active_ || boost_starting_) return;
    if (index > 0) pending_auto_boost_ = false;
    const auto* n = currentSelectedNode();
    boost_btn_->setEnabled(n && !probing_);
    probe_ping_btn_->setEnabled(n && !probing_);
    node_combo_->setToolTip(n ? QString("%1:%2").arg(QString::fromStdString(n->ip)).arg(n->port) : QString());
    relay_ping_ms_.reset();
    ping_graph_->clearSamples();
    refreshPingLabels();
    if (n && !probing_) onPingTimerTick();
}

void MainWindow::onProbeNodesPing() {
    if (current_nodes_.empty() || probing_ || boost_active_ || boost_starting_) return;
    const auto request = active_node_req_.load();
    std::vector<RelayNode> sample;
    for (int i : filtered_node_indices_) {
        if (std::none_of(sample.begin(), sample.end(), [&](const auto& n) {
                return n.ip == current_nodes_[i].ip && n.port == current_nodes_[i].port;
            }))
            sample.push_back(current_nodes_[i]);
        if (sample.size() == 12) break;
    }
    if (sample.empty()) return;
    probing_ = true;
    probe_ping_btn_->setEnabled(false);
    setUiText(probe_ping_btn_, QT_TR_NOOP("Checking…"));
    setUiText(hero_status_pill_, QT_TR_NOOP("Choosing a relay…"));
    boost_btn_->setEnabled(false);
    runInBackground([this, request, sample] {
        std::vector<std::pair<std::string, int>> results(sample.size());
        std::vector<std::thread> threads;
        for (size_t i = 0; i < sample.size(); ++i)
            threads.emplace_back([&, i] {
                results[i] = {endpoint(sample[i]), measure_tcp_rtt_ms(sample[i].ip, sample[i].port, 1500)};
            });
        for (auto& t : threads) t.join();
        QMetaObject::invokeMethod(
            this,
            [this, request, results] {
                if (request != active_node_req_) return;
                int reached = 0;
                for (const auto& [id, ms] : results) {
                    measured_node_rtt_[id] = ms;
                    if (ms >= 0) ++reached;
                }
                probing_ = false;
                setUiText(probe_ping_btn_, QT_TR_NOOP("Check ping"));
                appendLog(tr("[ping] %1 of %2 relays responded.").arg(reached).arg(results.size()));
                repopulateNodeCombo();
                setUiText(hero_status_pill_, reached ? QT_TR_NOOP("Ready to connect")
                                                   : QT_TR_NOOP("No relays responded. Check the region."));
                if (!reached) pending_auto_boost_ = false;
                finishAutoBoost();
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::finishAutoBoost() {
    if (!pending_auto_boost_) return;
    pending_auto_boost_ = false;
    if (!quick_boost_ || login_->isVisible() || content_pages_->currentIndex() != 2 || !boost_btn_->isEnabled() ||
        boost_starting_ || boost_active_)
        return;
    if (currentRoutingModeKey() == "global") {
        setUiText(hero_status_pill_, QT_TR_NOOP("Confirm boosting for all applications"));
        return;
    }
    if (currentRoutingModeKey() == "routes" && current_vpn_cidrs_.empty()) return;
    onToggleBoost();
}

void MainWindow::onPingTimerTick() {
    if (shutting_down_.load() || smoke_test_) return;
    // Probe only when Boost cockpit is visible or boost is active
    if (!boost_active_ && (probing_ || content_pages_->currentIndex() != 2)) return;

    const auto* node = currentSelectedNode();
    if (!node || node->ip.empty() || node->port == 0) return;

    bool expected = false;
    if (!ping_probe_busy_.compare_exchange_strong(expected, true)) return;

    std::string ip = node->ip;
    uint16_t port = node->port;
    std::string nid = endpoint(*node);

    const auto req = active_node_req_.load();
    runInBackground([this, ip, port, nid, req]() {
        int rtt_ms = measure_tcp_rtt_ms(ip, port, 1200);
        ping_probe_busy_.store(false);
        if (shutting_down_.load()) return;

        QMetaObject::invokeMethod(
            this,
            [this, nid, rtt_ms, req]() {
                if (req != active_node_req_) return;
                const auto* cur = currentSelectedNode();
                if (!cur || endpoint(*cur) != nid) return;
                relay_ping_ms_ = rtt_ms;
                if (rtt_ms >= 0) {
                    measured_node_rtt_[nid] = rtt_ms;
                    ping_graph_->addSample(rtt_ms + std::max<int64_t>(0, cur->rtt));
                }
                refreshPingLabels();
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::refreshPingLabels() {
    const auto* node = currentSelectedNode();
    if (!relay_ping_ms_ || *relay_ping_ms_ < 0) {
        ping_big_lbl_->setText(tr("— ms"));
        const auto message = relay_ping_ms_ ? tr("No reply from relay")
                                            : node ? tr("Measuring latency…") : tr("Select a relay");
        ping_graph_->setSubtitle(message);
        ping_detail_lbl_->setText(relay_ping_ms_ ? message : QString());
        return;
    }
    ping_big_lbl_->setText(tr("~%1 ms").arg(qRound64(ping_graph_->lastPing())));
    QString detail = tr("Relay %1 ms").arg(*relay_ping_ms_);
    if (node && node->rtt >= 0) detail += tr("  •  Route %1 ms").arg(node->rtt);
    detail += tr("  •  Jitter %1 ms").arg(QString::number(ping_graph_->jitter(), 'f', 1));
    ping_detail_lbl_->setText(detail);
}

void MainWindow::checkGameActivity(const QByteArray& flows) {
    if (!boost_active_ || stopping_ || shutting_down_) return;
    const auto request = ++activity_request_;
    if (flows.isEmpty()) {
        updateGameActivity({});
        return;
    }
    const auto* game = findGameByGid(selected_gid_);
    const GameIdentity identity{QString::fromStdString(selected_game_name_),
                                game ? QString::fromStdString(game->search_string) : QString(),
                                game_process_names_.value(QString::fromStdString(selected_gid_))};
    // Only the GUI user's sockets and processes are visible to this worker.
    workers_.start([this, request, identity, flows] {
        const auto activity = detectGameActivity(identity, flows);
        QMetaObject::invokeMethod(
            this,
            [this, request, activity] {
                if (request == activity_request_ && boost_active_ && !stopping_ && !shutting_down_)
                    updateGameActivity(activity);
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::updateGameActivity(const GameActivity& activity) {
    const auto now = monotonic_ms();
    const bool was_playing = instance_count_ > 0;
    const bool playing = activity.instances > 0;
    if (playing) {
        last_reply_ms_ = activity.last_ms;
        if (!was_playing) {
            active_since_ms_ = std::max(activity.first_ms, last_pause_ms_);
            elapsed_timer_.start(500);
        }
    } else if (was_playing) {
        last_pause_ms_ = std::min(now, last_reply_ms_ + FlowActivity::idle_ms);
        played_ms_ += std::max<int64_t>(0, last_pause_ms_ - active_since_ms_);
        active_since_ms_ = 0;
        elapsed_timer_.stop();
    }
    instance_count_ = activity.instances;
    if (playing != was_playing) {
        appendLog(playing ? tr("[boost] The game is receiving data through GearUP.") : tr("[boost] Timer paused."));
        updateActivityStatus();
        updateGameCards();
        updateTrayState();
    }
    refreshPlayTime();
}

void MainWindow::refreshPlayTime() {
    const auto now = monotonic_ms();
    if (instance_count_ && now - last_reply_ms_ >= FlowActivity::idle_ms) {
        updateGameActivity({});
        return;
    }
    const auto seconds = (played_ms_ + (instance_count_ ? now - active_since_ms_ : 0)) / 1000;
    hero_game_sub_->setText(QString("%1:%2:%3")
                                .arg(seconds / 3600, 2, 10, QChar('0'))
                                .arg(seconds / 60 % 60, 2, 10, QChar('0'))
                                .arg(seconds % 60, 2, 10, QChar('0')));
    if (overlay_->isVisible()) refreshOverlay();
}

void MainWindow::updateActivityStatus() {
    const bool playing = instance_count_ > 0;
    for (auto* label : {activity_hint_, hero_status_pill_}) {
        label->setProperty("playing", playing);
        label->style()->unpolish(label);
        label->style()->polish(label);
    }
    ping_graph_->setBoostActive(playing);
    if (!boost_active_ || stopping_) return;
    setUiText(hero_status_pill_, playing ? QT_TR_NOOP("Boosting") : QT_TR_NOOP("Connected"));
    activity_hint_->setToolTip(playing
        ? tr("The timer pauses when the game stops receiving replies from the server.")
        : tr("Already in game? Check Settings → Game detection."));
    if (playing)
        activity_hint_->setText(tr("Receiving data through GearUP"));
    else if (played_ms_)
        activity_hint_->setText(tr("No server replies. Timer paused."));
    else if (currentRoutingModeKey() == "cgroup")
        activity_hint_->setText(tr("Waiting for the game. Launch it via GearUP or gearup-run."));
    else
        activity_hint_->setText(tr("Waiting for the first reply from the game server"));
}

QString MainWindow::connectionStatus() const {
    if (instance_count_) return tr("Boosting");
    return played_ms_ ? tr("Connected · Timer paused") : tr("Connected · Waiting for game");
}

QString MainWindow::cardStatus() const {
    if (boost_starting_) return tr("Connecting");
    if (!boost_active_) return {};
    return instance_count_ ? tr("Active") : tr("Connected");
}

void MainWindow::updateGameCards() {
    for (auto* cards : {&my_game_cards_, &catalog_cards_})
        for (auto* card : *cards)
            card->setBoostStatus(card->gid().toStdString() == selected_gid_ ? cardStatus() : QString());
}

void MainWindow::setBoostUiState(const char* statusText, bool active, bool busy) {
    boost_active_ = active;
    boost_starting_ = busy;
    setUiText(hero_status_pill_, statusText);
    boost_btn_->setObjectName(active || busy ? "stop" : "primary");
    setUiText(boost_btn_, active ? QT_TR_NOOP("Disconnect")
                                 : busy ? QT_TR_NOOP("Cancel boost") : QT_TR_NOOP("Boost game"));
    boost_btn_->setEnabled(active || busy || currentSelectedNode());
    boost_btn_->style()->unpolish(boost_btn_);
    boost_btn_->style()->polish(boost_btn_);
    ++activity_request_;
    instance_count_ = 0;
    played_ms_ = active_since_ms_ = last_reply_ms_ = last_pause_ms_ = 0;
    elapsed_timer_.stop();
    hero_game_sub_->setText("00:00:00");
    showConnectedLayout(active);
    updateActivityStatus();
    if (!active) overlay_->hide();
    updateLauncherHint();
    for (QWidget* w : QList<QWidget*>{mode_combo_, zone_combo_, node_combo_, node_filter_edit_,
                                      refresh_nodes_btn_, probe_ping_btn_})
        w->setEnabled(!active && !busy);
    updateGameCards();
    updateTrayState();
}

void MainWindow::updateTrayState() {
    if (!tray_icon_) return;
    if (tray_stop_action_) tray_stop_action_->setEnabled(boost_active_ || boost_starting_);
    if (boost_active_) {
        tray_icon_->setToolTip(
            QString("GearUP Linux — %1 • %2").arg(QString::fromStdString(selected_game_name_),
                                                  connectionStatus()));
    } else if (boost_starting_) {
        tray_icon_->setToolTip(tr("GearUP Linux — Connecting…"));
    } else {
        tray_icon_->setToolTip(tr("GearUP Linux — Disconnected"));
    }
}

void MainWindow::onToggleBoost() {
    if (boost_proc_ && boost_proc_->state() != QProcess::NotRunning) {
        appendLog(tr("[boost] Requesting shutdown…"));
        stopBoostProcess(false);
        return;
    }

    if (smoke_test_ || !loggedIn() || probing_ || login_->isVisible()) return;
    if (selected_gid_.empty() || selected_sid_.empty()) {
        QMessageBox::warning(this, "GearUP Linux", tr("Select a game and region first."));
        return;
    }
    const RelayNode* chosen = currentSelectedNode();
    if (!chosen) {
        QMessageBox::warning(this, "GearUP Linux", tr("Select a relay."));
        return;
    }

    QString mode = currentRoutingModeKey();
    QString routesPath;
    if (mode == "routes") {
        if (current_vpn_cidrs_.empty()) {
            QMessageBox::warning(
                this, "GearUP Linux",
                tr("GearUP could not find routes for this game.\nSelect Via gearup-run or All applications."));
            return;
        }
        routesPath = activeRoutesPath();
        std::string rerr;
        if (!write_routes_file(routesPath.toStdString(), current_vpn_cidrs_, current_bypass_cidrs_, &rerr)) {
            QMessageBox::critical(this, "GearUP Linux",
                                  tr("Could not write the routes file: ") + QString::fromStdString(rerr));
            return;
        }
    }

    QString gearup_bin = findCompanionBinary("gearup-linux");
    QString elev_script = findHelperScript("gearup-elevated-boost.sh");
    QString tproxy_script = findHelperScript("gearup-tproxy.sh");
    QString pkexec_bin = QStandardPaths::findExecutable("pkexec");

    if (gearup_bin.isEmpty() || elev_script.isEmpty() || tproxy_script.isEmpty()) {
        QMessageBox::critical(
            this, "GearUP Linux",
            tr("Missing helper files:\ngearup-linux: %1\nelevated: %2\ntproxy: %3")
                .arg(gearup_bin, elev_script, tproxy_script));
        return;
    }
    if (pkexec_bin.isEmpty()) {
        QMessageBox::critical(this, "GearUP Linux", tr("Could not find pkexec. Install polkit and pkexec."));
        return;
    }

    QStringList args = {
        elev_script,
        "--mode",
        mode,
        "--uid",
        QString::number(static_cast<unsigned long>(::getuid())),
        "--session-file",
        QString::fromStdString(SavedSession::default_path()),
        "--bin",
        gearup_bin,
        "--tproxy",
        tproxy_script,
        "--gid",
        QString::fromStdString(selected_gid_),
        "--sid",
        QString::fromStdString(selected_sid_),
        "--node-ip",
        QString::fromStdString(chosen->ip),
        "--node-port",
        QString::number(chosen->port),
        "--node-udp-port",
        QString::number(chosen->udp_port ? chosen->udp_port : chosen->port),
        "--tcp-port",
        "19800",
        "--udp-port",
        "19801",
    };
    if (!routesPath.isEmpty()) {
        args << "--routes-file" << routesPath;
    }
    if (!chosen->id.empty()) {
        args << "--acc-id" << QString::fromStdString(chosen->id);
    }
    if (!selected_game_name_.empty()) {
        args << "--game-name" << QString::fromStdString(selected_game_name_);
    }
    int zone_idx = zone_combo_->currentIndex();
    if (zone_idx >= 0 && static_cast<std::size_t>(zone_idx) < current_zones_.size()) {
        const auto& z = current_zones_[static_cast<std::size_t>(zone_idx)];
        if (!z.zid.empty()) args << "--zone-id" << QString::fromStdString(z.zid);
        if (!z.zone_name.empty()) args << "--zone-name" << QString::fromStdString(z.zone_name);
        if (!z.server_name.empty()) args << "--server-name" << QString::fromStdString(z.server_name);
    }

    appendLog(tr("[boost] Starting '%1' mode via %2 (%3:%4)…")
                  .arg(mode, QString::fromStdString(chosen->name), QString::fromStdString(chosen->ip))
                  .arg(chosen->port));
    startBoostProcess(pkexec_bin, args);
}

void MainWindow::startBoostProcess(const QString& program, const QStringList& args) {
    prev_tcp_tx_ = 0;
    prev_tcp_rx_ = 0;
    prev_stats_ms_ = 0;

    stopping_ = false;
    stdout_buffer_.clear();
    boost_proc_ = std::make_unique<QProcess>(this);
    connect(boost_proc_.get(), &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        appendLog("[boost] " + boost_proc_->errorString());
        setBoostUiState(QT_TR_NOOP("Could not start pkexec"), false, false);
    });
    connect(boost_proc_.get(), &QProcess::readyReadStandardOutput, this, &MainWindow::onBoostStdout);
    connect(boost_proc_.get(), &QProcess::readyReadStandardError, this, &MainWindow::onBoostStderr);
    connect(boost_proc_.get(), QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            &MainWindow::onBoostFinished);

    setBoostUiState(QT_TR_NOOP("Connecting…"), false, true);
    boost_proc_->start(program, args);
}

void MainWindow::stopBoostProcess(bool waitForExit) {
    if (!boost_proc_ || boost_proc_->state() == QProcess::NotRunning) return;
    if (!stopping_) {
        stopping_ = true;
        boost_btn_->setEnabled(false);
        setUiText(hero_status_pill_, QT_TR_NOOP("Disconnecting…"));
        boost_proc_->write("STOP\n");
        boost_proc_->closeWriteChannel();
    }
    if (waitForExit) {
        if (!boost_proc_->waitForFinished(4000)) {
            boost_proc_->terminate();
            boost_proc_->waitForFinished(1500);
        }
    }
}

void MainWindow::onBoostStdout() {
    if (!boost_proc_) return;
    feedBoostOutput(boost_proc_->readAllStandardOutput());
}

void MainWindow::feedBoostOutput(const QByteArray& data) {
    stdout_buffer_ += data;
    while (true) {
        const auto end = stdout_buffer_.indexOf('\n');
        if (end < 0) break;
        const QString line = QString::fromUtf8(stdout_buffer_.left(end)).trimmed();
        stdout_buffer_.remove(0, end + 1);
        if (!line.isEmpty()) readBoostLine(line);
    }
}

void MainWindow::readBoostLine(const QString& line) {
    if (line.startsWith("[boost-ready]")) {
        if (!stopping_ && !boost_active_) {
            setBoostUiState(QT_TR_NOOP("Connected"), true, false);
            appendLog(tr("[boost] Tunnel connected."));
        }
        return;
    }
    static const QRegularExpression statsRe(
        R"(\[stats\]\s+tcp_active=(\d+)\s+tcp_total=(\d+)\s+tcp_tx=(\d+)B\s+tcp_rx=(\d+)B\s+udp_sessions=(\d+)\s+udp_tx=(\d+)\s+udp_rx=(\d+))");

    auto m = statsRe.match(line);
    if (m.hasMatch()) {
        uint64_t txB = m.captured(3).toULongLong();
        uint64_t rxB = m.captured(4).toULongLong();
        int64_t nowMs = QDateTime::currentMSecsSinceEpoch();
        double txRate = 0.0;
        double rxRate = 0.0;
        if (prev_stats_ms_ > 0 && nowMs > prev_stats_ms_) {
            double dt = static_cast<double>(nowMs - prev_stats_ms_) / 1000.0;
            if (txB >= prev_tcp_tx_) txRate = static_cast<double>(txB - prev_tcp_tx_) / dt;
            if (rxB >= prev_tcp_rx_) rxRate = static_cast<double>(rxB - prev_tcp_rx_) / dt;
        }
        prev_tcp_tx_ = txB;
        prev_tcp_rx_ = rxB;
        prev_stats_ms_ = nowMs;

        metric_tcp_val_->setText(m.captured(1) + " / " + m.captured(2));
        metric_udp_val_->setText(m.captured(5));
        metric_udp_val_->setProperty("packets", QStringList{m.captured(6), m.captured(7)});
        metric_udp_val_->setToolTip(tr("Packets  ↑ %1   ↓ %2").arg(m.captured(6), m.captured(7)));
        metric_tx_val_->setText(formatRate(txRate));
        metric_rx_val_->setText(formatRate(rxRate));
        metric_tx_val_->setToolTip(formatBytes(txB));
        metric_rx_val_->setToolTip(formatBytes(rxB));
        const auto suffix = line.mid(m.capturedEnd());
        checkGameActivity(suffix.startsWith(" flows=") ? suffix.mid(7).toLatin1() : QByteArray());
        return;
    }
    if (line.startsWith("[stats]")) return;
    QString redacted = line;
    redacted.replace(QRegularExpression("session_id=\\S+"), "session_id=…");
    appendLog(redacted);
}

void MainWindow::onBoostStderr() {
    if (!boost_proc_) return;
    QString text = QString::fromUtf8(boost_proc_->readAllStandardError());
    for (const QString& rawLine : text.split('\n', Qt::SkipEmptyParts)) {
        QString line = rawLine.trimmed();
        if (!line.isEmpty()) appendLog("[err] " + line.section("Raw:", 0, 0));
    }
}

void MainWindow::onBoostFinished(int exitCode, QProcess::ExitStatus status) {
    onBoostStdout();
    onBoostStderr();
    appendLog(tr("[boost] Process exited with code %1.").arg(exitCode));
    const bool failed = !stopping_ && (exitCode || status == QProcess::CrashExit);
    setBoostUiState(failed ? QT_TR_NOOP("Connection failed. Check the log.") : QT_TR_NOOP("Disconnected"),
                    false, false);
    stopping_ = false;
    metric_udp_val_->setProperty("packets", {});
    for (auto* label : {metric_tcp_val_, metric_udp_val_, metric_tx_val_, metric_rx_val_}) {
        label->setText("—");
        label->setToolTip({});
    }
}

void MainWindow::saveLauncher() {
    if (selected_gid_.empty()) return;
    auto gid = QString::fromStdString(selected_gid_);
    auto path = custom_game_edit_->text().trimmed();
    if (path.isEmpty())
        launcher_paths_.remove(gid);
    else
        launcher_paths_[gid] = path;
    updateLauncherHint();
    saveUiPrefs();
}

void MainWindow::onBrowseCustomGame() {
    const auto path = QFileDialog::getOpenFileName(this, tr("Choose a game or launcher"), QDir::homePath());
    if (!path.isEmpty()) {
        custom_game_edit_->setText(path);
        saveLauncher();
    }
}

void MainWindow::updateLauncherHint() {
    const bool steam = !steam_id_.isEmpty() && custom_game_edit_->text().trimmed().isEmpty();
    custom_game_edit_->setPlaceholderText(steam ? "Steam  ·  " + QString::fromStdString(selected_game_name_)
                                                : tr("Path to the game or launcher"));
    if (steam && currentRoutingModeKey() == "cgroup")
        setUiText(launch_hint_, QT_TR_NOOP("Add gearup-run to your Steam launch options first."));
    else if (currentRoutingModeKey() == "cgroup")
        setUiText(launch_hint_, QT_TR_NOOP("Launch the game here or via gearup-run."));
    else if (steam)
        setUiText(launch_hint_, QT_TR_NOOP("You can launch the game directly from Steam."));
    else
        setUiText(launch_hint_, QT_TR_NOOP("Launch the game here or from your usual launcher."));
}

void MainWindow::onLaunchCustomGame() {
    if (custom_game_edit_->text().trimmed().isEmpty() && !steam_id_.isEmpty()) {
        const auto url = QUrl("steam://run/" + steam_id_);
        if (!QDesktopServices::openUrl(url))
            setUiText(launch_hint_, QT_TR_NOOP("Could not open Steam."));
        else
            setUiText(launch_hint_, QT_TR_NOOP("Launch request sent to Steam."));
        return;
    }
    if (custom_game_edit_->text().trimmed().isEmpty()) onBrowseCustomGame();
    const auto exe = custom_game_edit_->text().trimmed();
    if (exe.isEmpty()) return;
    QFileInfo file(exe);
    if (!file.isFile() || !file.isExecutable()) {
        setUiText(launch_hint_, QT_TR_NOOP("Choose a Linux executable or launcher."));
        return;
    }
    saveLauncher();
    QString command = file.absoluteFilePath();
    QStringList args;
    if (currentRoutingModeKey() == "cgroup") {
        args = {"--user", "--scope", "--slice=gearup.slice", "--", command};
        command = "systemd-run";
    }
    bool ok = QProcess::startDetached(command, args, file.absolutePath());
    setUiText(launch_hint_, ok ? QT_TR_NOOP("Launch request sent.") : QT_TR_NOOP("Could not launch the game."));
    appendLog("[launch] " + launch_hint_->text() + " " + file.fileName());
}

void MainWindow::onCopySteamOptions() {
    QString runner = findCompanionBinary("gearup-run");
    if (runner.isEmpty()) runner = findHelperScript("gearup-run");
    if (runner.isEmpty()) runner = "gearup-run";
    if (runner.contains(' ')) runner = "\"" + runner + "\"";
    QApplication::clipboard()->setText(runner + " %command%");
    setUiText(launch_hint_, QT_TR_NOOP("Steam launch options copied."));
}

void MainWindow::onTrayActivated(QSystemTrayIcon::ActivationReason reason) {
    if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
        if (isVisible() && !isMinimized()) {
            hide();
        } else {
            showNormal();
            raise();
            activateWindow();
        }
    }
}

void MainWindow::onQuitFromTray() {
    really_quit_ = true;
    close();
}

}  // namespace gearup::gui
