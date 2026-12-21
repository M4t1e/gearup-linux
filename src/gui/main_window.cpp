#include "main_window.hpp"

#include "http_oauth.hpp"
#include "json.hpp"
#include "proto.hpp"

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
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace gearup::gui {

namespace {

bool ensure_auth_in_worker(ControlClient& ctrl, SavedSession& sess, std::string* err) {
    if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, err)) {
        return false;
    }
    auto resp = ctrl.auth_init(sess, err);
    if (!resp) return false;
    int res = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
    if (res != 0 && res != 200) {
        if (err) *err = "Авторизация не принята сервером (result=" + std::to_string(res) + "). Войдите заново.";
        return false;
    }
    if (auto* v = resp->find("token"); v && !v->as_string().empty()) sess.token = v->as_string();
    if (auto* v = resp->find("password"); v && !v->as_string().empty()) sess.password = v->as_string();
    if (auto* v = resp->find("channel"); v && !v->as_string().empty()) sess.channel = v->as_string();
    if (auto* v = resp->find("vip")) sess.vip = v->as_int(sess.vip);
    if (auto* v = resp->find("expire_time")) sess.expire_time = v->as_int(sess.expire_time);
    if (auto* v = resp->find("nickname"); v && !v->as_string().empty()) sess.nickname = v->as_string();
    sess.save();
    return true;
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

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle("GearUP Linux — Нативный ускоритель игр");
    resize(1060, 750);
    setMinimumSize(900, 650);

    session_ = SavedSession::load_or_init();
    setupUi();
    applyDarkStyle();
    loadUiPrefs();
    refreshAccountHeader();

    bool logged_in = !session_.phone_uid.empty() && !session_.token.empty();
    pages_->setCurrentIndex(logged_in ? 1 : 0);
    back_to_dash_btn_->setVisible(logged_in);

    appendLog(QString("[ui] GearUP Linux GUI готов (протокол v%1, RE build %2).")
                  .arg(ControlClient::default_client_version())
                  .arg(proto::build_9240::kBinaryProvenanceVersion));
    if (logged_in) {
        appendLog("[ui] Найдена сохранённая сессия, загружаю список игр...");
        onRefreshGames();
    } else {
        appendLog("[ui] Выполните вход через браузер (Google/Steam/Discord/VK) или Email.");
    }
}

MainWindow::~MainWindow() {
    shutting_down_ = true;
    cancel_oauth_ = true;
    joinOAuthThread();
    stopBoostProcess(true);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    saveUiPrefs();
    if (boost_proc_ && boost_proc_->state() != QProcess::NotRunning) {
        appendLog("[ui] Останавливаю ускорение и очищаю nftables перед выходом...");
        stopBoostProcess(true);
    }
    shutting_down_ = true;
    cancel_oauth_ = true;
    joinOAuthThread();
    event->accept();
}

void MainWindow::joinOAuthThread() {
    if (oauth_thread_.joinable()) {
        oauth_thread_.join();
    }
}

void MainWindow::runInBackground(std::function<void()> fn) {
    std::thread([this, fn = std::move(fn)]() {
        if (!shutting_down_.load()) {
            fn();
        }
    }).detach();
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

QString MainWindow::formatBytes(uint64_t bytes) {
    if (bytes >= 1024ULL * 1024ULL) {
        return QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 1) + " MiB";
    }
    if (bytes >= 1024ULL) {
        return QString::number(static_cast<double>(bytes) / 1024.0, 'f', 1) + " KiB";
    }
    return QString::number(bytes) + " B";
}

void MainWindow::setupUi() {
    auto* root = new QWidget(this);
    auto* mainLayout = new QVBoxLayout(root);
    mainLayout->setContentsMargins(16, 14, 16, 12);
    mainLayout->setSpacing(12);

    // --- Header bar ---
    auto* headerFrame = new QFrame(root);
    headerFrame->setObjectName("card");
    auto* headerLayout = new QHBoxLayout(headerFrame);
    headerLayout->setContentsMargins(14, 10, 14, 10);

    auto* titleCol = new QVBoxLayout();
    titleCol->setSpacing(2);
    auto* titleLbl = new QLabel("GearUP Linux", headerFrame);
    titleLbl->setObjectName("appTitle");
    auto* subLbl = new QLabel(
        QString("Нативный C++20 клиент • протокол GearUP PC (v%1)")
            .arg(ControlClient::default_client_version()),
        headerFrame);
    subLbl->setObjectName("mutedLabel");
    titleCol->addWidget(titleLbl);
    titleCol->addWidget(subLbl);
    headerLayout->addLayout(titleCol);
    headerLayout->addStretch();

    account_badge_ = new QLabel("Не выполнен вход", headerFrame);
    account_badge_->setObjectName("badgeOff");
    headerLayout->addWidget(account_badge_);

    test_conn_btn_ = new QPushButton("Тест связи", headerFrame);
    test_conn_btn_->setObjectName("secondaryBtn");
    connect(test_conn_btn_, &QPushButton::clicked, this, &MainWindow::onTestHandshake);
    headerLayout->addWidget(test_conn_btn_);

    switch_account_btn_ = new QPushButton("Войти", headerFrame);
    switch_account_btn_->setObjectName("secondaryBtn");
    connect(switch_account_btn_, &QPushButton::clicked, this, &MainWindow::onShowLoginPage);
    headerLayout->addWidget(switch_account_btn_);

    logout_btn_ = new QPushButton("Выйти", headerFrame);
    logout_btn_->setObjectName("dangerSmallBtn");
    connect(logout_btn_, &QPushButton::clicked, this, &MainWindow::onLogout);
    headerLayout->addWidget(logout_btn_);

    mainLayout->addWidget(headerFrame);

    // --- Stacked pages (0 = Login, 1 = Dashboard) ---
    pages_ = new QStackedWidget(root);

    // Page 0: Login
    auto* loginPage = new QWidget(pages_);
    auto* loginOuter = new QVBoxLayout(loginPage);
    loginOuter->setContentsMargins(0, 0, 0, 0);
    loginOuter->addStretch();

    auto* loginCard = new QFrame(loginPage);
    loginCard->setObjectName("card");
    loginCard->setMaximumWidth(780);
    auto* lc = new QVBoxLayout(loginCard);
    lc->setContentsMargins(24, 22, 24, 22);
    lc->setSpacing(12);

    auto* loginHdr = new QLabel("Вход в аккаунт GearUP Booster PC", loginCard);
    loginHdr->setObjectName("sectionTitle");
    auto* loginHint = new QLabel(
        "Выберите способ входа — откроется официальная страница GearUP в браузере.\n"
        "После входа в браузере окно автоматически подхватит сессию.",
        loginCard);
    loginHint->setObjectName("mutedLabel");
    loginHint->setWordWrap(true);
    lc->addWidget(loginHdr);
    lc->addWidget(loginHint);

    auto* providerRow = new QHBoxLayout();
    providerRow->setSpacing(10);
    const std::pair<const char*, const char*> providers[] = {
        {"Google", "google"},
        {"Steam", "steam"},
        {"Discord", "discord"},
        {"VK", "vk"},
    };
    for (const auto& [label, key] : providers) {
        auto* btn = new QPushButton(QString("Войти через %1").arg(label), loginCard);
        btn->setObjectName("providerBtn");
        QString prov = QString::fromUtf8(key);
        connect(btn, &QPushButton::clicked, this, [this, prov]() { onOAuthProvider(prov); });
        providerRow->addWidget(btn);
    }
    lc->addLayout(providerRow);

    auto* statusRow = new QHBoxLayout();
    oauth_status_label_ = new QLabel("", loginCard);
    oauth_status_label_->setObjectName("accentLabel");
    oauth_status_label_->setWordWrap(true);
    oauth_cancel_btn_ = new QPushButton("Отмена", loginCard);
    oauth_cancel_btn_->setObjectName("secondaryBtn");
    oauth_cancel_btn_->setVisible(false);
    connect(oauth_cancel_btn_, &QPushButton::clicked, this, &MainWindow::onCancelOAuth);
    statusRow->addWidget(oauth_status_label_, 1);
    statusRow->addWidget(oauth_cancel_btn_);
    lc->addLayout(statusRow);

    oauth_url_edit_ = new QLineEdit(loginCard);
    oauth_url_edit_->setReadOnly(true);
    oauth_url_edit_->setPlaceholderText("Ссылка OAuth (если браузер не открылся автоматически)");
    oauth_url_edit_->setVisible(false);
    lc->addWidget(oauth_url_edit_);

    auto* sep = new QFrame(loginCard);
    sep->setFrameShape(QFrame::HLine);
    sep->setObjectName("divider");
    lc->addWidget(sep);

    auto* emailLbl = new QLabel("Или вход по Email-коду:", loginCard);
    emailLbl->setObjectName("mutedLabel");
    lc->addWidget(emailLbl);

    auto* emailRow = new QHBoxLayout();
    email_edit_ = new QLineEdit(loginCard);
    email_edit_->setPlaceholderText("you@example.com");
    email_send_btn_ = new QPushButton("Отправить код", loginCard);
    email_send_btn_->setObjectName("secondaryBtn");
    connect(email_send_btn_, &QPushButton::clicked, this, &MainWindow::onSendEmailCode);
    emailRow->addWidget(email_edit_, 1);
    emailRow->addWidget(email_send_btn_);
    lc->addLayout(emailRow);

    auto* codeRow = new QHBoxLayout();
    email_code_edit_ = new QLineEdit(loginCard);
    email_code_edit_->setPlaceholderText("Код из письма");
    email_login_btn_ = new QPushButton("Войти по коду", loginCard);
    email_login_btn_->setObjectName("secondaryBtn");
    connect(email_login_btn_, &QPushButton::clicked, this, &MainWindow::onVerifyEmailCode);
    codeRow->addWidget(email_code_edit_, 1);
    codeRow->addWidget(email_login_btn_);
    lc->addLayout(codeRow);

    back_to_dash_btn_ = new QPushButton("← Вернуться к выбору игр", loginCard);
    back_to_dash_btn_->setObjectName("secondaryBtn");
    connect(back_to_dash_btn_, &QPushButton::clicked, this, &MainWindow::onShowDashboardPage);
    lc->addWidget(back_to_dash_btn_, 0, Qt::AlignRight);

    auto* centerRow = new QHBoxLayout();
    centerRow->addStretch();
    centerRow->addWidget(loginCard);
    centerRow->addStretch();
    loginOuter->addLayout(centerRow);
    loginOuter->addStretch();
    pages_->addWidget(loginPage);

    // Page 1: Dashboard
    auto* dashPage = new QWidget(pages_);
    auto* dashLayout = new QHBoxLayout(dashPage);
    dashLayout->setContentsMargins(0, 0, 0, 0);
    dashLayout->setSpacing(12);

    // Left panel: Games catalog
    auto* gamesCard = new QFrame(dashPage);
    gamesCard->setObjectName("card");
    gamesCard->setMinimumWidth(330);
    auto* gl = new QVBoxLayout(gamesCard);
    gl->setContentsMargins(14, 14, 14, 14);
    gl->setSpacing(10);

    auto* gHeader = new QHBoxLayout();
    auto* gTitle = new QLabel("Игры", gamesCard);
    gTitle->setObjectName("sectionTitle");
    refresh_games_btn_ = new QPushButton("Обновить", gamesCard);
    refresh_games_btn_->setObjectName("secondaryBtn");
    connect(refresh_games_btn_, &QPushButton::clicked, this, &MainWindow::onRefreshGames);
    gHeader->addWidget(gTitle);
    gHeader->addStretch();
    gHeader->addWidget(refresh_games_btn_);
    gl->addLayout(gHeader);

    search_edit_ = new QLineEdit(gamesCard);
    search_edit_->setPlaceholderText("Поиск игры (например, Genshin)...");
    connect(search_edit_, &QLineEdit::textChanged, this, &MainWindow::onGameFilterChanged);
    gl->addWidget(search_edit_);

    games_list_ = new QListWidget(gamesCard);
    games_list_->setObjectName("gamesList");
    connect(games_list_, &QListWidget::itemSelectionChanged, this, &MainWindow::onGameSelected);
    gl->addWidget(games_list_, 1);

    dashLayout->addWidget(gamesCard, 4);

    // Right panel: Boost control + Game launch
    auto* rightCol = new QVBoxLayout();
    rightCol->setSpacing(12);

    auto* boostCard = new QFrame(dashPage);
    boostCard->setObjectName("card");
    auto* bl = new QVBoxLayout(boostCard);
    bl->setContentsMargins(16, 12, 16, 12);
    bl->setSpacing(8);

    selected_game_title_ = new QLabel("Выберите игру в списке слева", boostCard);
    selected_game_title_->setObjectName("sectionTitle");
    bl->addWidget(selected_game_title_);

    auto* zoneLbl = new QLabel("Регион / игровой сервер:", boostCard);
    zoneLbl->setObjectName("mutedLabel");
    zone_combo_ = new QComboBox(boostCard);
    zone_combo_->setMinimumHeight(34);
    connect(zone_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onZoneChanged);
    bl->addWidget(zoneLbl);
    bl->addWidget(zone_combo_);

    auto* nodeHdr = new QHBoxLayout();
    auto* nodeLbl = new QLabel("Нода ускорения:", boostCard);
    nodeLbl->setObjectName("mutedLabel");
    refresh_nodes_btn_ = new QPushButton("Обновить ноды", boostCard);
    refresh_nodes_btn_->setObjectName("secondaryBtn");
    refresh_nodes_btn_->setMinimumHeight(30);
    connect(refresh_nodes_btn_, &QPushButton::clicked, this, &MainWindow::onRefreshNodes);
    nodeHdr->addWidget(nodeLbl);
    nodeHdr->addStretch();
    nodeHdr->addWidget(refresh_nodes_btn_);
    bl->addLayout(nodeHdr);

    node_combo_ = new QComboBox(boostCard);
    node_combo_->setMinimumHeight(34);
    bl->addWidget(node_combo_);

    boost_btn_ = new QPushButton("ВКЛЮЧИТЬ УСКОРЕНИЕ (BOOST)", boostCard);
    boost_btn_->setObjectName("boostBtnStart");
    boost_btn_->setFixedHeight(44);
    boost_btn_->setEnabled(false);
    connect(boost_btn_, &QPushButton::clicked, this, &MainWindow::onToggleBoost);
    bl->addWidget(boost_btn_);

    boost_state_label_ = new QLabel("Статус: отключено", boostCard);
    boost_state_label_->setObjectName("mutedLabel");
    boost_state_label_->setWordWrap(true);
    telemetry_label_ = new QLabel("Трафик: TCP 0 | UDP 0", boostCard);
    telemetry_label_->setObjectName("mutedLabel");
    telemetry_label_->setWordWrap(true);
    bl->addWidget(boost_state_label_);
    bl->addWidget(telemetry_label_);

    rightCol->addWidget(boostCard);

    // Game launch card
    auto* launchCard = new QFrame(dashPage);
    launchCard->setObjectName("card");
    auto* lcl = new QVBoxLayout(launchCard);
    lcl->setContentsMargins(18, 14, 18, 14);
    lcl->setSpacing(10);

    auto* launchTitle = new QLabel("Запуск игры через GearUP (cgroup2: gearup.slice)", launchCard);
    launchTitle->setObjectName("sectionTitle");
    lcl->addWidget(launchTitle);

    auto* quickRow = new QHBoxLayout();
    genshin_btn_ = new QPushButton("Запустить Genshin Impact (AAGL)", launchCard);
    genshin_btn_->setObjectName("launchBtn");
    bool has_aagl = QFileInfo::exists("/usr/bin/an-anime-game-launcher");
    genshin_btn_->setEnabled(has_aagl);
    if (!has_aagl) {
        genshin_btn_->setToolTip("/usr/bin/an-anime-game-launcher не найден — выберите свой лаунчер ниже");
    }
    connect(genshin_btn_, &QPushButton::clicked, this, &MainWindow::onLaunchGenshin);

    copy_steam_btn_ = new QPushButton("Скопировать для Steam", launchCard);
    copy_steam_btn_->setObjectName("secondaryBtn");
    connect(copy_steam_btn_, &QPushButton::clicked, this, &MainWindow::onCopySteamOptions);
    quickRow->addWidget(genshin_btn_, 1);
    quickRow->addWidget(copy_steam_btn_);
    lcl->addLayout(quickRow);

    auto* customRow = new QHBoxLayout();
    custom_game_edit_ = new QLineEdit(launchCard);
    custom_game_edit_->setPlaceholderText("Путь к любому лаунчеру/игре (Lutris, Heroic, скрипт...)");
    browse_game_btn_ = new QPushButton("Обзор...", launchCard);
    browse_game_btn_->setObjectName("secondaryBtn");
    connect(browse_game_btn_, &QPushButton::clicked, this, &MainWindow::onBrowseCustomGame);
    launch_custom_btn_ = new QPushButton("Запустить", launchCard);
    launch_custom_btn_->setObjectName("secondaryBtn");
    connect(launch_custom_btn_, &QPushButton::clicked, this, &MainWindow::onLaunchCustomGame);
    customRow->addWidget(custom_game_edit_, 1);
    customRow->addWidget(browse_game_btn_);
    customRow->addWidget(launch_custom_btn_);
    lcl->addLayout(customRow);

    rightCol->addWidget(launchCard);
    rightCol->addStretch();

    dashLayout->addLayout(rightCol, 6);
    pages_->addWidget(dashPage);

    // Splitter between main content and logs
    auto* splitter = new QSplitter(Qt::Vertical, root);
    splitter->addWidget(pages_);

    auto* logCard = new QFrame(splitter);
    logCard->setObjectName("card");
    auto* logLayout = new QVBoxLayout(logCard);
    logLayout->setContentsMargins(12, 8, 12, 10);
    logLayout->setSpacing(6);

    auto* logHdr = new QHBoxLayout();
    auto* logTitle = new QLabel("Лог работы", logCard);
    logTitle->setObjectName("mutedLabel");
    auto* clearLogBtn = new QPushButton("Очистить", logCard);
    clearLogBtn->setObjectName("secondaryBtn");
    connect(clearLogBtn, &QPushButton::clicked, this, [this]() { log_view_->clear(); });
    logHdr->addWidget(logTitle);
    logHdr->addStretch();
    logHdr->addWidget(clearLogBtn);
    logLayout->addLayout(logHdr);

    log_view_ = new QPlainTextEdit(logCard);
    log_view_->setReadOnly(true);
    log_view_->setMaximumBlockCount(1000);
    log_view_->setObjectName("logView");
    logLayout->addWidget(log_view_);

    splitter->addWidget(logCard);
    splitter->setStretchFactor(0, 5);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({530, 145});

    mainLayout->addWidget(splitter, 1);
    setCentralWidget(root);
}

void MainWindow::applyDarkStyle() {
    setStyleSheet(R"(
        QMainWindow, QWidget {
            background-color: #0e131a;
            color: #e6edf7;
            font-family: "Inter", "Noto Sans", "Segoe UI", sans-serif;
            font-size: 13px;
        }
        QFrame#card {
            background-color: #161d28;
            border: 1px solid #253042;
            border-radius: 10px;
        }
        QFrame#divider {
            color: #253042;
            background-color: #253042;
            max-height: 1px;
        }
        QLabel#appTitle {
            font-size: 18px;
            font-weight: 700;
            color: #ffffff;
            background: transparent;
        }
        QLabel#sectionTitle {
            font-size: 15px;
            font-weight: 600;
            color: #f0f6fc;
            background: transparent;
        }
        QLabel#mutedLabel {
            color: #8b9bb4;
            font-size: 12px;
            background: transparent;
        }
        QLabel#accentLabel {
            color: #1ee3b5;
            font-weight: 600;
            background: transparent;
        }
        QLabel#badgeOn {
            background-color: #11382f;
            color: #26f0be;
            border: 1px solid #1e6b58;
            border-radius: 12px;
            padding: 4px 10px;
            font-weight: 600;
            font-size: 12px;
        }
        QLabel#badgeOff {
            background-color: #232a36;
            color: #9ba9bf;
            border: 1px solid #354154;
            border-radius: 12px;
            padding: 4px 10px;
            font-size: 12px;
        }
        QLineEdit, QComboBox, QListWidget, QPlainTextEdit {
            background-color: #0d1219;
            color: #e6edf7;
            border: 1px solid #2a374b;
            border-radius: 7px;
            padding: 6px 10px;
        }
        QLineEdit:focus, QComboBox:focus, QListWidget:focus {
            border-color: #1ee3b5;
        }
        QListWidget#gamesList::item {
            padding: 8px 10px;
            border-radius: 6px;
            margin: 2px 0;
        }
        QListWidget#gamesList::item:selected {
            background-color: #163b3a;
            color: #ffffff;
            border: 1px solid #1ee3b5;
        }
        QListWidget#gamesList::item:hover {
            background-color: #1c2533;
        }
        QPlainTextEdit#logView {
            font-family: "JetBrains Mono", "Fira Code", monospace;
            font-size: 11px;
            color: #b7c5d9;
        }
        QPushButton {
            border-radius: 7px;
            padding: 7px 14px;
            font-weight: 600;
        }
        QPushButton#secondaryBtn {
            background-color: #1f2938;
            color: #dce6f5;
            border: 1px solid #314056;
        }
        QPushButton#secondaryBtn:hover {
            background-color: #29364a;
            border-color: #465b78;
        }
        QPushButton#providerBtn {
            background-color: #1b2636;
            color: #ffffff;
            border: 1px solid #314663;
            padding: 10px 12px;
        }
        QPushButton#providerBtn:hover {
            background-color: #163b3a;
            border-color: #1ee3b5;
        }
        QPushButton#boostBtnStart {
            background-color: #0fb891;
            color: #071311;
            border: none;
            font-size: 15px;
            font-weight: 700;
        }
        QPushButton#boostBtnStart:hover {
            background-color: #1ee3b5;
        }
        QPushButton#boostBtnStart:disabled {
            background-color: #253042;
            color: #697991;
        }
        QPushButton#boostBtnStop {
            background-color: #d9384a;
            color: #ffffff;
            border: none;
            font-size: 15px;
            font-weight: 700;
        }
        QPushButton#boostBtnStop:hover {
            background-color: #f0485b;
        }
        QPushButton#launchBtn {
            background-color: #214e8a;
            color: #ffffff;
            border: 1px solid #3673c2;
            padding: 8px 14px;
        }
        QPushButton#launchBtn:hover {
            background-color: #2b64b0;
        }
        QPushButton#launchBtn:disabled {
            background-color: #1e2633;
            color: #67758a;
            border-color: #2a3445;
        }
        QPushButton#dangerSmallBtn {
            background-color: #361d24;
            color: #ff8e9b;
            border: 1px solid #632c37;
        }
        QPushButton#dangerSmallBtn:hover {
            background-color: #4d242f;
        }
    )");
}

void MainWindow::loadUiPrefs() {
    std::ifstream ifs(uiPrefsPath().toStdString());
    if (!ifs) return;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    auto j = JsonValue::parse(ss.str());
    if (!j || !j->is_object()) return;
    if (auto* v = j->find("last_gid")) selected_gid_ = v->as_string();
    if (auto* v = j->find("last_sid")) selected_sid_ = v->as_string();
    if (auto* v = j->find("search")) search_edit_->setText(QString::fromStdString(v->as_string()));
    if (auto* v = j->find("custom_game")) custom_game_edit_->setText(QString::fromStdString(v->as_string()));
}

void MainWindow::saveUiPrefs() const {
    std::filesystem::path p(uiPrefsPath().toStdString());
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    JsonValue j = JsonValue::object();
    j["last_gid"] = selected_gid_;
    j["last_sid"] = selected_sid_;
    j["search"] = search_edit_ ? search_edit_->text().toStdString() : "";
    j["custom_game"] = custom_game_edit_ ? custom_game_edit_->text().toStdString() : "";
    std::ofstream ofs(p, std::ios::trunc);
    if (ofs) ofs << j.dump(2) << "\n";
}

void MainWindow::refreshAccountHeader() {
    bool logged_in = !session_.phone_uid.empty() && !session_.token.empty();
    if (logged_in) {
        QString label = !session_.nickname.empty()
                            ? QString::fromStdString(session_.nickname)
                            : QString::fromStdString(session_.phone_uid);
        if (session_.vip > 0) {
            label += " • VIP";
            if (session_.expire_time > 0) {
                // Control Plane returns expire_time in Unix milliseconds (e.g. 1798383783000).
                QDateTime dt = (session_.expire_time > 100000000000LL)
                                   ? QDateTime::fromMSecsSinceEpoch(session_.expire_time)
                                   : QDateTime::fromSecsSinceEpoch(session_.expire_time);
                label += " до " + dt.toString("dd.MM.yyyy");
            }
        }
        account_badge_->setText(label);
        account_badge_->setObjectName("badgeOn");
        switch_account_btn_->setText("Аккаунт");
        logout_btn_->setVisible(true);
    } else {
        account_badge_->setText("Не выполнен вход");
        account_badge_->setObjectName("badgeOff");
        switch_account_btn_->setText("Войти");
        logout_btn_->setVisible(false);
    }
    account_badge_->style()->unpolish(account_badge_);
    account_badge_->style()->polish(account_badge_);
}

void MainWindow::appendLog(const QString& line) {
    QString ts = QDateTime::currentDateTime().toString("HH:mm:ss");
    log_view_->appendPlainText(QString("[%1] %2").arg(ts, line));
}

void MainWindow::onTestHandshake() {
    test_conn_btn_->setEnabled(false);
    appendLog("[test] Проверяю RSA-512 -> RC4 -> AuthInit(95537) с glg.booster.gearupportal.com:8764...");
    SavedSession snap = session_;
    runInBackground([this, snap]() {
        ControlClient ctrl;
        std::string err;
        bool ok = ctrl.connect_and_handshake(
            proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, &err);
        QString msg;
        if (!ok) {
            msg = QString("[test] Ошибка handshake: %1").arg(QString::fromStdString(err));
        } else {
            auto r = ctrl.auth_init(snap, &err, /*force_guest=*/true);
            if (!r) {
                msg = QString("[test] Handshake OK, но AuthInit(95537) ошибка: %1")
                          .arg(QString::fromStdString(err));
            } else {
                int code = r->find("result") ? static_cast<int>(r->find("result")->as_int(-1)) : -1;
                QString reg = r->find("ip_region") ? QString::fromStdString(r->find("ip_region")->as_string()) : "?";
                msg = QString("[test] OK! RC4 ключ получен, AuthInit(95537) -> result=%1 (регион %2, ver=%3).")
                          .arg(code)
                          .arg(reg)
                          .arg(ctrl.client_version());
            }
        }
        QMetaObject::invokeMethod(this, [this, msg]() {
            appendLog(msg);
            test_conn_btn_->setEnabled(true);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onOAuthProvider(const QString& provider) {
    cancel_oauth_ = true;
    joinOAuthThread();
    cancel_oauth_ = false;

    oauth_status_label_->setText("Получаю ссылку OAuth...");
    oauth_cancel_btn_->setVisible(true);
    oauth_url_edit_->setVisible(false);
    appendLog(QString("[oauth] Запрос ссылки входа (%1)...").arg(provider));

    std::string prov = provider.toStdString();
    oauth_thread_ = std::thread([this, prov]() {
        std::string err;
        auto urls = oauth::fetch_oauth_urls(&err);
        if (!urls || cancel_oauth_.load()) {
            QMetaObject::invokeMethod(this, [this, err]() {
                if (!cancel_oauth_.load()) {
                    oauth_status_label_->setText("Ошибка OAuth: " + QString::fromStdString(err));
                    appendLog("[oauth] FAIL: " + QString::fromStdString(err));
                }
                oauth_cancel_btn_->setVisible(false);
            }, Qt::QueuedConnection);
            return;
        }

        auto it = urls->provider_urls.find(prov);
        if (it == urls->provider_urls.end()) {
            QMetaObject::invokeMethod(this, [this, prov]() {
                oauth_status_label_->setText("Провайдер недоступен: " + QString::fromStdString(prov));
                oauth_cancel_btn_->setVisible(false);
            }, Qt::QueuedConnection);
            return;
        }

        std::string url = it->second;
        QMetaObject::invokeMethod(this, [this, url]() {
            QString qurl = QString::fromStdString(url);
            oauth_url_edit_->setText(qurl);
            oauth_url_edit_->setVisible(true);
            oauth_status_label_->setText("Открыт браузер — завершите вход в аккаунт GearUP...");
            appendLog("[oauth] Открываю браузер для входа...");
            QDesktopServices::openUrl(QUrl(qurl));
        }, Qt::QueuedConnection);

        oauth::OAuthStatus done;
        for (int i = 0; i < 150 && !cancel_oauth_.load() && !shutting_down_.load(); ++i) {
            auto st = oauth::poll_oauth_status(urls->token);
            if (st && st->completed) {
                done = *st;
                break;
            }
            for (int ms = 0; ms < 20 && !cancel_oauth_.load() && !shutting_down_.load(); ++ms) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }

        if (cancel_oauth_.load() || shutting_down_.load()) {
            return;
        }
        if (!done.completed) {
            QMetaObject::invokeMethod(this, [this]() {
                oauth_status_label_->setText("Время ожидания входа истекло.");
                oauth_cancel_btn_->setVisible(false);
                appendLog("[oauth] Таймаут ожидания входа.");
            }, Qt::QueuedConnection);
            return;
        }

        SavedSession new_sess = SavedSession::load_or_init();
        ControlClient ctrl;
        if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, &err)) {
            QMetaObject::invokeMethod(this, [this, err]() {
                oauth_status_label_->setText("Ошибка Control Plane: " + QString::fromStdString(err));
                oauth_cancel_btn_->setVisible(false);
                appendLog("[login] Handshake fail: " + QString::fromStdString(err));
            }, Qt::QueuedConnection);
            return;
        }

        auto login_resp = ctrl.login_authcode(done.mobile, done.mcode, new_sess, &err);
        if (!login_resp) {
            QMetaObject::invokeMethod(this, [this, err]() {
                oauth_status_label_->setText("Ошибка входа: " + QString::fromStdString(err));
                oauth_cancel_btn_->setVisible(false);
                appendLog("[login] cmd=95554 fail: " + QString::fromStdString(err));
            }, Qt::QueuedConnection);
            return;
        }

        int res = login_resp->find("result") ? static_cast<int>(login_resp->find("result")->as_int(-1)) : -1;
        if (res != 0 && res != 200) {
            std::string raw = login_resp->dump();
            QMetaObject::invokeMethod(this, [this, res, raw]() {
                oauth_status_label_->setText(QString("Сервер отклонил вход (result=%1)").arg(res));
                oauth_cancel_btn_->setVisible(false);
                appendLog("[login] Rejected: " + QString::fromStdString(raw));
            }, Qt::QueuedConnection);
            return;
        }

        update_session_fields(new_sess, *login_resp, done.mobile);
        if (auto auth_resp = ctrl.auth_init(new_sess)) {
            update_session_fields(new_sess, *auth_resp, new_sess.phone_uid);
        }
        new_sess.save();

        QMetaObject::invokeMethod(this, [this, new_sess]() {
            session_ = new_sess;
            oauth_status_label_->setText("Вход выполнен!");
            oauth_cancel_btn_->setVisible(false);
            oauth_url_edit_->setVisible(false);
            back_to_dash_btn_->setVisible(true);
            refreshAccountHeader();
            pages_->setCurrentIndex(1);
            appendLog("[login] Успешный вход! Сессия сохранена (0600). Загружаю список игр...");
            onRefreshGames();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onCancelOAuth() {
    cancel_oauth_ = true;
    oauth_status_label_->setText("Вход отменён.");
    oauth_cancel_btn_->setVisible(false);
    oauth_url_edit_->setVisible(false);
}

void MainWindow::onSendEmailCode() {
    QString email = email_edit_->text().trimmed();
    if (email.isEmpty()) return;
    email_send_btn_->setEnabled(false);
    std::string email_s = email.toStdString();
    runInBackground([this, email_s]() {
        std::string err;
        bool ok = oauth::send_email_code(email_s, &err);
        QMetaObject::invokeMethod(this, [this, ok, err]() {
            email_send_btn_->setEnabled(true);
            if (ok) {
                oauth_status_label_->setText("Код отправлен на почту — введите его ниже.");
                appendLog("[email] Код подтверждения отправлен.");
            } else {
                oauth_status_label_->setText("Ошибка отправки: " + QString::fromStdString(err));
                appendLog("[email] FAIL: " + QString::fromStdString(err));
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onVerifyEmailCode() {
    QString email = email_edit_->text().trimmed();
    QString code = email_code_edit_->text().trimmed();
    if (email.isEmpty() || code.isEmpty()) return;
    email_login_btn_->setEnabled(false);
    std::string email_s = email.toStdString();
    std::string code_s = code.toStdString();

    runInBackground([this, email_s, code_s]() {
        std::string err;
        auto vr = oauth::verify_email_code(email_s, code_s, &err);
        if (!vr.ok) {
            std::string msg = err.empty() ? vr.message : err;
            QMetaObject::invokeMethod(this, [this, msg]() {
                email_login_btn_->setEnabled(true);
                oauth_status_label_->setText("Неверный код: " + QString::fromStdString(msg));
            }, Qt::QueuedConnection);
            return;
        }

        SavedSession new_sess = SavedSession::load_or_init();
        ControlClient ctrl;
        if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, &err)) {
            QMetaObject::invokeMethod(this, [this, err]() {
                email_login_btn_->setEnabled(true);
                oauth_status_label_->setText("Handshake fail: " + QString::fromStdString(err));
            }, Qt::QueuedConnection);
            return;
        }
        auto resp = ctrl.login_authcode(vr.mobile, vr.mcode, new_sess, &err);
        if (!resp) {
            QMetaObject::invokeMethod(this, [this, err]() {
                email_login_btn_->setEnabled(true);
                oauth_status_label_->setText("Ошибка входа: " + QString::fromStdString(err));
                appendLog("[email] cmd=95554 fail: " + QString::fromStdString(err));
            }, Qt::QueuedConnection);
            return;
        }
        int res = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
        if (res != 0 && res != 200) {
            std::string raw = resp->dump();
            QMetaObject::invokeMethod(this, [this, res, raw]() {
                email_login_btn_->setEnabled(true);
                oauth_status_label_->setText(QString("Сервер отклонил вход (result=%1)").arg(res));
                appendLog("[email] Rejected: " + QString::fromStdString(raw));
            }, Qt::QueuedConnection);
            return;
        }
        update_session_fields(new_sess, *resp, vr.mobile);
        if (auto auth_resp = ctrl.auth_init(new_sess)) {
            update_session_fields(new_sess, *auth_resp, new_sess.phone_uid);
        }
        new_sess.save();

        QMetaObject::invokeMethod(this, [this, new_sess]() {
            session_ = new_sess;
            email_login_btn_->setEnabled(true);
            back_to_dash_btn_->setVisible(true);
            refreshAccountHeader();
            pages_->setCurrentIndex(1);
            appendLog("[email] Успешный вход! Загружаю список игр...");
            onRefreshGames();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onLogout() {
    stopBoostProcess(true);
    session_.phone_uid.clear();
    session_.token.clear();
    session_.password.clear();
    session_.nickname.clear();
    session_.vip = 0;
    session_.expire_time = 0;
    session_.save();
    all_games_.clear();
    games_list_->clear();
    zone_combo_->clear();
    node_combo_->clear();
    back_to_dash_btn_->setVisible(false);
    refreshAccountHeader();
    pages_->setCurrentIndex(0);
    appendLog("[auth] Вы вышли из локальной сессии.");
}

void MainWindow::onShowLoginPage() {
    pages_->setCurrentIndex(0);
}

void MainWindow::onShowDashboardPage() {
    pages_->setCurrentIndex(1);
}

void MainWindow::onRefreshGames() {
    if (session_.phone_uid.empty() || session_.token.empty()) {
        pages_->setCurrentIndex(0);
        return;
    }
    refresh_games_btn_->setEnabled(false);
    appendLog("[games] Запрашиваю каталог игр (cmd=95539)...");
    SavedSession snap = session_;
    runInBackground([this, snap]() mutable {
        ControlClient ctrl;
        std::string err;
        if (!ensure_auth_in_worker(ctrl, snap, &err)) {
            QMetaObject::invokeMethod(this, [this, err]() {
                refresh_games_btn_->setEnabled(true);
                appendLog("[games] " + QString::fromStdString(err));
            }, Qt::QueuedConnection);
            return;
        }
        auto games = ctrl.get_game_list(&err);
        QMetaObject::invokeMethod(this, [this, snap, games, err]() {
            refresh_games_btn_->setEnabled(true);
            session_ = snap;
            refreshAccountHeader();
            if (!games) {
                appendLog("[games] Ошибка загрузки: " + QString::fromStdString(err));
                return;
            }
            all_games_ = *games;
            appendLog(QString("[games] Загружено игр: %1").arg(all_games_.size()));
            repopulateGameList();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onGameFilterChanged(const QString&) {
    repopulateGameList();
}

void MainWindow::repopulateGameList() {
    QString q = search_edit_->text().trimmed().toLower();
    games_list_->blockSignals(true);
    games_list_->clear();

    int restore_row = -1;
    int shown = 0;
    for (const auto& g : all_games_) {
        QString name = QString::fromStdString(g.name);
        QString sub = QString::fromStdString(g.subname);
        QString skey = QString::fromStdString(g.search_key);
        QString sstr = QString::fromStdString(g.search_string);
        QString gid = QString::fromStdString(g.gid);

        if (!q.isEmpty()) {
            QString hay = (name + " " + sub + " " + skey + " " + sstr + " " + gid).toLower();
            if (!hay.contains(q)) continue;
        }
        QString label = sub.isEmpty() ? name : QString("%1 (%2)").arg(name, sub);
        auto* item = new QListWidgetItem(label, games_list_);
        item->setData(Qt::UserRole, gid);
        item->setData(Qt::UserRole + 1, name);
        if (g.gid == selected_gid_) {
            restore_row = shown;
        }
        if (++shown >= 300 && q.isEmpty()) {
            break;  // Keep unfiltered initial list snappy; searching scans all_games_
        }
    }
    games_list_->blockSignals(false);
    if (restore_row >= 0) {
        games_list_->setCurrentRow(restore_row);
    }
}

void MainWindow::onGameSelected() {
    auto items = games_list_->selectedItems();
    if (items.isEmpty()) return;
    QString gid = items.first()->data(Qt::UserRole).toString();
    QString gname = items.first()->data(Qt::UserRole + 1).toString();
    selected_gid_ = gid.toStdString();
    selected_game_name_ = gname.toStdString();
    selected_game_title_->setText(QString("%1  (gid: %2)").arg(gname, gid));
    saveUiPrefs();

    zone_combo_->blockSignals(true);
    zone_combo_->clear();
    zone_combo_->addItem("Загрузка регионов...");
    zone_combo_->blockSignals(false);
    node_combo_->clear();
    boost_btn_->setEnabled(false);

    uint64_t req_id = ++active_zone_req_;
    SavedSession snap = session_;
    std::string gid_s = selected_gid_;
    appendLog(QString("[zones] Загружаю регионы для %1 (gid=%2)...").arg(gname, gid));

    runInBackground([this, snap, gid_s, req_id]() mutable {
        ControlClient ctrl;
        std::string err;
        if (!ensure_auth_in_worker(ctrl, snap, &err)) {
            QMetaObject::invokeMethod(this, [this, req_id, err]() {
                if (req_id != active_zone_req_.load()) return;
                appendLog("[zones] " + QString::fromStdString(err));
            }, Qt::QueuedConnection);
            return;
        }
        auto zones = ctrl.get_game_zones(gid_s, &err);
        QMetaObject::invokeMethod(this, [this, req_id, zones, err]() {
            if (req_id != active_zone_req_.load()) return;
            zone_combo_->blockSignals(true);
            zone_combo_->clear();
            current_zones_.clear();
            if (!zones || zones->empty()) {
                zone_combo_->addItem("(регионы не найдены)");
                zone_combo_->blockSignals(false);
                appendLog("[zones] Ошибка/пусто: " + QString::fromStdString(err));
                return;
            }
            current_zones_ = *zones;
            int select_idx = 0;
            for (std::size_t i = 0; i < current_zones_.size(); ++i) {
                const auto& z = current_zones_[i];
                QString txt = QString::fromStdString(z.zone_name);
                if (!z.server_name.empty() && z.server_name != z.zone_name) {
                    txt += " — " + QString::fromStdString(z.server_name);
                }
                if (z.is_auto) txt += " [Авто]";
                zone_combo_->addItem(txt, QString::fromStdString(z.sid));
                if (z.sid == selected_sid_) select_idx = static_cast<int>(i);
            }
            zone_combo_->setCurrentIndex(select_idx);
            zone_combo_->blockSignals(false);
            onZoneChanged(select_idx);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onZoneChanged(int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= current_zones_.size()) return;
    selected_sid_ = current_zones_[static_cast<std::size_t>(index)].sid;
    saveUiPrefs();
    onRefreshNodes();
}

void MainWindow::onRefreshNodes() {
    if (selected_gid_.empty() || selected_sid_.empty()) return;
    node_combo_->clear();
    node_combo_->addItem("Загрузка нод...");
    boost_btn_->setEnabled(false);

    uint64_t req_id = ++active_node_req_;
    SavedSession snap = session_;
    std::string gid_s = selected_gid_;
    std::string sid_s = selected_sid_;
    appendLog(QString("[nodes] Запрашиваю ноды (gid=%1, sid=%2)...").arg(
        QString::fromStdString(gid_s), QString::fromStdString(sid_s)));

    runInBackground([this, snap, gid_s, sid_s, req_id]() mutable {
        ControlClient ctrl;
        std::string err;
        if (!ensure_auth_in_worker(ctrl, snap, &err)) {
            QMetaObject::invokeMethod(this, [this, req_id, err]() {
                if (req_id != active_node_req_.load()) return;
                appendLog("[nodes] " + QString::fromStdString(err));
            }, Qt::QueuedConnection);
            return;
        }
        auto res = ctrl.get_acc_nodes(snap.phone_uid, gid_s, sid_s, "", &err, /*tun2proxy_only=*/true);
        std::string region = ctrl.ip_region();
        QMetaObject::invokeMethod(this, [this, req_id, res, region, err]() {
            if (req_id != active_node_req_.load()) return;
            node_combo_->clear();
            current_nodes_.clear();
            if (!res || res->nodes.empty()) {
                node_combo_->addItem("(ноды недоступны)");
                appendLog("[nodes] Не удалось получить ноды: " + QString::fromStdString(err));
                return;
            }
            const std::string reg_suffix = region.empty() ? std::string() : (", " + region);
            auto is_local_ingress = [&](const RelayNode& n) {
                return !reg_suffix.empty() && n.ingress_name.size() >= reg_suffix.size() &&
                       n.ingress_name.compare(n.ingress_name.size() - reg_suffix.size(),
                                              reg_suffix.size(), reg_suffix) == 0;
            };
            current_nodes_ = res->nodes;
            std::stable_sort(current_nodes_.begin(), current_nodes_.end(),
                             [&](const RelayNode& a, const RelayNode& b) {
                                 return is_local_ingress(a) > is_local_ingress(b);
                             });
            for (std::size_t i = 0; i < current_nodes_.size(); ++i) {
                const auto& n = current_nodes_[i];
                QString prefix = is_local_ingress(n) ? "★ " : "";
                QString txt = QString("%1[#%2] %3").arg(prefix).arg(i).arg(
                    QString::fromStdString(n.name.empty() ? n.ip : n.name));
                if (!n.location.empty()) txt += QString(" (%1)").arg(QString::fromStdString(n.location));
                if (n.rtt >= 0) txt += QString(" • %1 ms").arg(n.rtt);
                txt += QString(" • %1:%2").arg(QString::fromStdString(n.ip)).arg(n.port);
                node_combo_->addItem(txt, static_cast<int>(i));
            }
            appendLog(QString("[nodes] Загружено tun2proxy-нод: %1 (регион входа: %2)")
                          .arg(current_nodes_.size())
                          .arg(region.empty() ? QString("auto") : QString::fromStdString(region)));
            boost_btn_->setEnabled(true);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::setBoostUiState(const QString& statusText, bool active, bool busy) {
    boost_active_ = active;
    boost_starting_ = busy;
    boost_state_label_->setText("Статус: " + statusText);
    boost_state_label_->setObjectName(active ? "accentLabel" : "mutedLabel");
    boost_state_label_->style()->unpolish(boost_state_label_);
    boost_state_label_->style()->polish(boost_state_label_);

    if (active || busy) {
        boost_btn_->setText(busy ? "ПОДКЛЮЧЕНИЕ... (ОТМЕНИТЬ)" : "ОСТАНОВИТЬ УСКОРЕНИЕ");
        boost_btn_->setObjectName("boostBtnStop");
        boost_btn_->setEnabled(true);
    } else {
        boost_btn_->setText("ВКЛЮЧИТЬ УСКОРЕНИЕ (BOOST)");
        boost_btn_->setObjectName("boostBtnStart");
        boost_btn_->setEnabled(!current_nodes_.empty());
    }
    boost_btn_->style()->unpolish(boost_btn_);
    boost_btn_->style()->polish(boost_btn_);

    games_list_->setEnabled(!active && !busy);
    zone_combo_->setEnabled(!active && !busy);
    node_combo_->setEnabled(!active && !busy);
    refresh_games_btn_->setEnabled(!active && !busy);
    refresh_nodes_btn_->setEnabled(!active && !busy);
}

void MainWindow::onToggleBoost() {
    if (boost_proc_ && boost_proc_->state() != QProcess::NotRunning) {
        appendLog("[boost] Отправляю команду остановки...");
        stopBoostProcess(false);
        return;
    }

    if (selected_gid_.empty() || selected_sid_.empty()) {
        QMessageBox::warning(this, "GearUP Linux", "Сначала выберите игру и регион.");
        return;
    }

    QString gearup_bin = findCompanionBinary("gearup-linux");
    QString elev_script = findHelperScript("gearup-elevated-boost.sh");
    QString tproxy_script = findHelperScript("gearup-tproxy.sh");
    QString pkexec_bin = QStandardPaths::findExecutable("pkexec");

    if (gearup_bin.isEmpty() || elev_script.isEmpty() || tproxy_script.isEmpty()) {
        QMessageBox::critical(
            this, "GearUP Linux",
            QString("Не найдены вспомогательные файлы:\ngearup-linux: %1\nelevated: %2\ntproxy: %3")
                .arg(gearup_bin, elev_script, tproxy_script));
        return;
    }
    if (pkexec_bin.isEmpty()) {
        QMessageBox::critical(this, "GearUP Linux", "Не найден pkexec (polkit). Установите polkit.");
        return;
    }

    int node_idx = std::max(0, node_combo_->currentIndex());
    boost_proc_ = std::make_unique<QProcess>(this);
    connect(boost_proc_.get(), &QProcess::readyReadStandardOutput, this, &MainWindow::onBoostStdout);
    connect(boost_proc_.get(), &QProcess::readyReadStandardError, this, &MainWindow::onBoostStderr);
    connect(boost_proc_.get(), QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &MainWindow::onBoostFinished);

    QStringList args = {
        elev_script,
        "--uid", QString::number(static_cast<unsigned long>(::getuid())),
        "--session-file", QString::fromStdString(SavedSession::default_path()),
        "--bin", gearup_bin,
        "--tproxy", tproxy_script,
        "--gid", QString::fromStdString(selected_gid_),
        "--sid", QString::fromStdString(selected_sid_),
        "--node-index", QString::number(node_idx),
        "--tcp-port", "19800",
        "--udp-port", "19801",
    };

    if (static_cast<std::size_t>(node_idx) < current_nodes_.size()) {
        const auto& n = current_nodes_[static_cast<std::size_t>(node_idx)];
        args << "--node-ip" << QString::fromStdString(n.ip)
             << "--node-port" << QString::number(n.port)
             << "--node-udp-port" << QString::number(n.udp_port ? n.udp_port : n.port);
        if (!n.id.empty()) {
            args << "--acc-id" << QString::fromStdString(n.id);
        }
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

    setBoostUiState("запрос прав администратора (pkexec)...", false, true);
    appendLog("[boost] Запускаю pkexec для настройки TPROXY и подключения к ноде...");
    boost_proc_->start(pkexec_bin, args);
}

void MainWindow::stopBoostProcess(bool waitForExit) {
    if (!boost_proc_ || boost_proc_->state() == QProcess::NotRunning) return;
    boost_proc_->write("STOP\n");
    boost_proc_->closeWriteChannel();
    if (waitForExit) {
        if (!boost_proc_->waitForFinished(4000)) {
            boost_proc_->terminate();
            boost_proc_->waitForFinished(1500);
        }
    }
}

void MainWindow::onBoostStdout() {
    if (!boost_proc_) return;
    QString text = QString::fromUtf8(boost_proc_->readAllStandardOutput());
    static const QRegularExpression statsRe(
        R"(\[stats\]\s+tcp_active=(\d+)\s+tcp_total=(\d+)\s+tcp_tx=(\d+)B\s+tcp_rx=(\d+)B\s+udp_sessions=(\d+)\s+udp_tx=(\d+)\s+udp_rx=(\d+))");

    for (const QString& rawLine : text.split('\n', Qt::SkipEmptyParts)) {
        QString line = rawLine.trimmed();
        if (line.isEmpty()) continue;
        if (line.startsWith("[boost-ready]")) {
            setBoostUiState("ускорение активно (" + line.mid(14) + ")", true, false);
        }
        auto m = statsRe.match(line);
        if (m.hasMatch()) {
            telemetry_label_->setText(
                QString("Трафик: TCP актив %1 (%2 ↑ / %3 ↓)  |  UDP сессий %4 (%5 ↑ / %6 ↓ пак.)")
                    .arg(m.captured(1),
                         formatBytes(m.captured(3).toULongLong()),
                         formatBytes(m.captured(4).toULongLong()),
                         m.captured(5), m.captured(6), m.captured(7)));
            continue;
        }
        appendLog(line);
    }
}

void MainWindow::onBoostStderr() {
    if (!boost_proc_) return;
    QString text = QString::fromUtf8(boost_proc_->readAllStandardError());
    for (const QString& rawLine : text.split('\n', Qt::SkipEmptyParts)) {
        QString line = rawLine.trimmed();
        if (!line.isEmpty()) appendLog("[err] " + line);
    }
}

void MainWindow::onBoostFinished(int exitCode, QProcess::ExitStatus) {
    appendLog(QString("[boost] Процесс завершён (code=%1). Правила nftables очищены.").arg(exitCode));
    setBoostUiState("отключено", false, false);
    telemetry_label_->setText("Трафик: TCP 0 | UDP 0");
}

void MainWindow::onLaunchGenshin() {
    QStringList args = {"--user", "--scope", "--slice=gearup.slice", "--", "/usr/bin/an-anime-game-launcher"};
    if (QProcess::startDetached("systemd-run", args)) {
        appendLog("[launch] Запущен Genshin Impact (AAGL) внутри gearup.slice.");
    } else {
        appendLog("[launch] Ошибка запуска systemd-run для AAGL.");
    }
}

void MainWindow::onBrowseCustomGame() {
    QString path = QFileDialog::getOpenFileName(this, "Выберите игру или лаунчер", QDir::homePath());
    if (!path.isEmpty()) {
        custom_game_edit_->setText(path);
        saveUiPrefs();
    }
}

void MainWindow::onLaunchCustomGame() {
    QString cmd = custom_game_edit_->text().trimmed();
    if (cmd.isEmpty()) return;
    saveUiPrefs();
    QStringList args = {"--user", "--scope", "--slice=gearup.slice", "--", cmd};
    if (QProcess::startDetached("systemd-run", args)) {
        appendLog("[launch] Запущено в gearup.slice: " + cmd);
    } else {
        appendLog("[launch] Не удалось запустить: " + cmd);
    }
}

void MainWindow::onCopySteamOptions() {
    QString runner = findCompanionBinary("gearup-run");
    if (runner.isEmpty()) runner = findHelperScript("gearup-run");
    if (runner.isEmpty()) runner = "gearup-run";
    QString opts = runner + " %command%";
    if (auto* cb = QApplication::clipboard()) {
        cb->setText(opts);
    }
    appendLog("[steam] Скопировано в буфер обмена: " + opts);
}

}  // namespace gearup::gui
