#include "main_window.hpp"

#include "http_oauth.hpp"
#include "json.hpp"
#include "proto.hpp"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace gearup::gui {

namespace {

constexpr const char* kDefaultGenshinGid = "5f6ea85c04c215619202cbb4";

QString rgba_css(const QColor& c, int alpha) {
    return QString("rgba(%1, %2, %3, %4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(alpha);
}

QIcon themed_icon(const QString& primary, const QString& fallback = {}) {
    QIcon ic = QIcon::fromTheme(primary);
    if (!ic.isNull()) return ic;
    if (!fallback.isEmpty()) {
        ic = QIcon::fromTheme(fallback);
        if (!ic.isNull()) return ic;
    }
    return {};
}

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

QString pick_game_art_url(const GameEntry& g) {
    if (!g.card_url.empty()) return QString::fromStdString(g.card_url);
    if (!g.bg_url.empty()) return QString::fromStdString(g.bg_url);
    if (!g.logo_url.empty()) return QString::fromStdString(g.logo_url);
    return {};
}

QString pick_game_icon_url(const GameEntry& g) {
    if (!g.logo_url.empty()) return QString::fromStdString(g.logo_url);
    if (!g.card_url.empty()) return QString::fromStdString(g.card_url);
    return {};
}

}  // namespace

MainWindow::MainWindow(bool smoke_test, QWidget* parent)
    : QMainWindow(parent), smoke_test_(smoke_test) {
    setWindowTitle("GearUP Linux");
    resize(1120, 740);
    setMinimumSize(940, 640);

    art_cache_ = new ArtCache(this);
    connect(art_cache_, &ArtCache::artReady, this, &MainWindow::onArtReady);

    session_ = SavedSession::load_or_init();
    setupUi();
    applyNativeKdeTheme();
    loadUiPrefs();
    refreshAccountHeader();
    if (!smoke_test_) {
        setupTray();
    }

    ping_timer_.setInterval(2000);
    connect(&ping_timer_, &QTimer::timeout, this, &MainWindow::onPingTimerTick);
    if (!smoke_test_) {
        ping_timer_.start();
    }

    const bool logged_in = !session_.phone_uid.empty() && !session_.token.empty();
    root_pages_->setCurrentIndex(logged_in ? 1 : 0);
    back_to_app_btn_->setVisible(logged_in);

    appendLog(QString("[ui] GearUP Linux готов (KDE Qt6 • протокол v%1, RE build %2).")
                  .arg(ControlClient::default_client_version())
                  .arg(proto::build_9240::kBinaryProvenanceVersion));

    if (!smoke_test_) {
        if (logged_in) {
            appendLog("[ui] Сессия загружена, обновляю каталог игр...");
            onRefreshGames();
        } else {
            appendLog("[ui] Выполните вход через браузер (Google/Steam/Discord/VK) или Email.");
        }
    }
}

MainWindow::~MainWindow() {
    shutting_down_ = true;
    cancel_oauth_ = true;
    ping_timer_.stop();
    joinOAuthThread();
    stopBoostProcess(true);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    saveUiPrefs();
    if (!smoke_test_ && !really_quit_ && tray_icon_ && tray_icon_->isVisible() &&
        (boost_active_ || boost_starting_)) {
        hide();
        if (!tray_notified_) {
            tray_notified_ = true;
            tray_icon_->showMessage(
                "GearUP Linux",
                "Ускорение продолжает работать в трее Plasma. Нажмите ПКМ по иконке для остановки или выхода.",
                QSystemTrayIcon::Information, 3500);
        }
        event->ignore();
        return;
    }

    if (boost_proc_ && boost_proc_->state() != QProcess::NotRunning) {
        appendLog("[ui] Останавливаю ускорение и очищаю nftables перед выходом...");
        stopBoostProcess(true);
    }
    shutting_down_ = true;
    cancel_oauth_ = true;
    ping_timer_.stop();
    joinOAuthThread();
    if (tray_icon_) tray_icon_->hide();
    event->accept();
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::PaletteChange) {
        applyNativeKdeTheme();
    }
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

void MainWindow::setupUi() {
    root_pages_ = new QStackedWidget(this);

    // =========================================================================
    // ROOT PAGE 0: Native KDE Login Page
    // =========================================================================
    auto* loginPage = new QWidget(root_pages_);
    auto* loginOuter = new QVBoxLayout(loginPage);
    loginOuter->setContentsMargins(24, 24, 24, 24);
    loginOuter->addStretch();

    auto* loginCard = new QFrame(loginPage);
    loginCard->setObjectName("kdeCard");
    loginCard->setMaximumWidth(760);
    loginCard->setMinimumWidth(560);
    auto* lc = new QVBoxLayout(loginCard);
    lc->setContentsMargins(28, 24, 28, 24);
    lc->setSpacing(14);

    auto* loginBrandRow = new QHBoxLayout();
    auto* loginIconLbl = new QLabel(loginCard);
    loginIconLbl->setPixmap(QApplication::windowIcon().pixmap(36, 36));
    auto* loginTitleCol = new QVBoxLayout();
    loginTitleCol->setSpacing(2);
    auto* loginHdr = new QLabel("Вход в аккаунт GearUP Booster PC", loginCard);
    loginHdr->setObjectName("heroTitle");
    auto* loginHint = new QLabel(
        "Откроется официальная страница GearUP в браузере — после входа клиент подхватит сессию автоматически.",
        loginCard);
    loginHint->setObjectName("mutedLabel");
    loginHint->setWordWrap(true);
    loginTitleCol->addWidget(loginHdr);
    loginTitleCol->addWidget(loginHint);
    loginBrandRow->addWidget(loginIconLbl, 0, Qt::AlignTop);
    loginBrandRow->addSpacing(10);
    loginBrandRow->addLayout(loginTitleCol, 1);
    lc->addLayout(loginBrandRow);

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
        btn->setMinimumHeight(38);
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
    sep->setObjectName("kdeDivider");
    lc->addWidget(sep);

    auto* emailLbl = new QLabel("Или вход по Email-коду:", loginCard);
    emailLbl->setObjectName("mutedLabel");
    lc->addWidget(emailLbl);

    auto* emailRow = new QHBoxLayout();
    email_edit_ = new QLineEdit(loginCard);
    email_edit_->setPlaceholderText("you@example.com");
    email_edit_->setMinimumHeight(34);
    email_send_btn_ = new QPushButton("Отправить код", loginCard);
    email_send_btn_->setMinimumHeight(34);
    connect(email_send_btn_, &QPushButton::clicked, this, &MainWindow::onSendEmailCode);
    emailRow->addWidget(email_edit_, 1);
    emailRow->addWidget(email_send_btn_);
    lc->addLayout(emailRow);

    auto* codeRow = new QHBoxLayout();
    email_code_edit_ = new QLineEdit(loginCard);
    email_code_edit_->setPlaceholderText("Код из письма");
    email_code_edit_->setMinimumHeight(34);
    email_login_btn_ = new QPushButton("Войти по коду", loginCard);
    email_login_btn_->setMinimumHeight(34);
    connect(email_login_btn_, &QPushButton::clicked, this, &MainWindow::onVerifyEmailCode);
    codeRow->addWidget(email_code_edit_, 1);
    codeRow->addWidget(email_login_btn_);
    lc->addLayout(codeRow);

    back_to_app_btn_ = new QPushButton("← Вернуться в GearUP Linux", loginCard);
    connect(back_to_app_btn_, &QPushButton::clicked, this, [this]() { root_pages_->setCurrentIndex(1); });
    lc->addWidget(back_to_app_btn_, 0, Qt::AlignRight);

    auto* centerRow = new QHBoxLayout();
    centerRow->addStretch();
    centerRow->addWidget(loginCard);
    centerRow->addStretch();
    loginOuter->addLayout(centerRow);
    loginOuter->addStretch();
    root_pages_->addWidget(loginPage);

    // =========================================================================
    // ROOT PAGE 1: Native KDE Plasma Shell (Left Sidebar + Stacked Content)
    // =========================================================================
    auto* shellPage = new QWidget(root_pages_);
    auto* shellLayout = new QHBoxLayout(shellPage);
    shellLayout->setContentsMargins(0, 0, 0, 0);
    shellLayout->setSpacing(0);

    // --- Left KDE Navigation Rail ---
    auto* sidebar = new QFrame(shellPage);
    sidebar->setObjectName("sidebar");
    sidebar->setFixedWidth(226);
    auto* sbLay = new QVBoxLayout(sidebar);
    sbLay->setContentsMargins(12, 14, 12, 12);
    sbLay->setSpacing(6);

    auto* brandRow = new QHBoxLayout();
    brandRow->setSpacing(10);
    auto* brandIcon = new QLabel(sidebar);
    brandIcon->setPixmap(QApplication::windowIcon().pixmap(32, 32));
    auto* brandTextCol = new QVBoxLayout();
    brandTextCol->setSpacing(0);
    auto* brandTitle = new QLabel("GearUP Linux", sidebar);
    brandTitle->setObjectName("brandTitle");
    auto* brandSub = new QLabel(QString("KDE Qt6 • v%1").arg(ControlClient::default_client_version()), sidebar);
    brandSub->setObjectName("mutedSmall");
    brandTextCol->addWidget(brandTitle);
    brandTextCol->addWidget(brandSub);
    brandRow->addWidget(brandIcon);
    brandRow->addLayout(brandTextCol, 1);
    sbLay->addLayout(brandRow);
    sbLay->addSpacing(10);

    nav_group_ = new QButtonGroup(this);
    nav_group_->setExclusive(true);

    auto makeNavBtn = [&](int id, const QString& text, const QIcon& icon) {
        auto* btn = new QToolButton(sidebar);
        btn->setObjectName("navBtn");
        btn->setText(text);
        btn->setIcon(icon);
        btn->setIconSize(QSize(20, 20));
        btn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        btn->setCheckable(true);
        btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        btn->setMinimumHeight(40);
        btn->setCursor(Qt::PointingHandCursor);
        nav_group_->addButton(btn, id);
        sbLay->addWidget(btn);
        return btn;
    };

    nav_my_games_ = makeNavBtn(0, "  Мои игры", themed_icon("applications-games", "emblem-favorite"));
    nav_catalog_ = makeNavBtn(1, "  Каталог игр", themed_icon("view-list-icons", "system-search"));
    nav_boost_ = makeNavBtn(2, "  Ускорение", themed_icon("speedometer", "network-wired"));
    nav_logs_ = makeNavBtn(3, "  Журнал и сеть", themed_icon("utilities-terminal", "network-connect"));
    connect(nav_group_, &QButtonGroup::idClicked, this, &MainWindow::onNavTabChanged);
    nav_boost_->setChecked(true);

    sbLay->addStretch();

    // Bottom Account Card in Sidebar
    auto* accCard = new QFrame(sidebar);
    accCard->setObjectName("kdeCard");
    auto* accLay = new QVBoxLayout(accCard);
    accLay->setContentsMargins(10, 10, 10, 10);
    accLay->setSpacing(6);

    sidebar_user_label_ = new QLabel("Не выполнен вход", accCard);
    sidebar_user_label_->setObjectName("cardTitle");
    sidebar_vip_badge_ = new QLabel("Гость", accCard);
    sidebar_vip_badge_->setObjectName("vipBadgeOff");
    sidebar_vip_badge_->setWordWrap(true);
    accLay->addWidget(sidebar_user_label_);
    accLay->addWidget(sidebar_vip_badge_);

    auto* accBtnRow = new QHBoxLayout();
    accBtnRow->setSpacing(6);
    sidebar_account_btn_ = new QPushButton("Аккаунт", accCard);
    sidebar_account_btn_->setIcon(themed_icon("user-identity", "system-users"));
    connect(sidebar_account_btn_, &QPushButton::clicked, this, &MainWindow::onShowLoginPage);
    sidebar_logout_btn_ = new QPushButton("", accCard);
    sidebar_logout_btn_->setIcon(themed_icon("system-log-out", "application-exit"));
    sidebar_logout_btn_->setToolTip("Выйти из аккаунта");
    sidebar_logout_btn_->setFixedWidth(34);
    connect(sidebar_logout_btn_, &QPushButton::clicked, this, &MainWindow::onLogout);
    accBtnRow->addWidget(sidebar_account_btn_, 1);
    accBtnRow->addWidget(sidebar_logout_btn_);
    accLay->addLayout(accBtnRow);

    sbLay->addWidget(accCard);
    shellLayout->addWidget(sidebar);

    // --- Main Content Stacked Pages ---
    content_pages_ = new QStackedWidget(shellPage);
    content_pages_->setContentsMargins(0, 0, 0, 0);

    // -------------------------------------------------------------------------
    // CONTENT PAGE 0: Мои игры (GearUP Visual Game Cards Grid)
    // -------------------------------------------------------------------------
    auto* myGamesPage = new QWidget(content_pages_);
    auto* mgLay = new QVBoxLayout(myGamesPage);
    mgLay->setContentsMargins(20, 18, 20, 18);
    mgLay->setSpacing(14);

    auto* mgHdr = new QHBoxLayout();
    auto* mgTitleCol = new QVBoxLayout();
    mgTitleCol->setSpacing(2);
    auto* mgTitle = new QLabel("Мои игры", myGamesPage);
    mgTitle->setObjectName("pageTitle");
    auto* mgSub = new QLabel("Закреплённые игры для быстрого запуска ускорения в один клик (работает с мультиокнами и любыми лаунчерами).", myGamesPage);
    mgSub->setObjectName("mutedLabel");
    mgTitleCol->addWidget(mgTitle);
    mgTitleCol->addWidget(mgSub);
    mgHdr->addLayout(mgTitleCol, 1);

    auto* addGameBtn = new QPushButton("Добавить игру из каталога", myGamesPage);
    addGameBtn->setIcon(themed_icon("list-add"));
    addGameBtn->setMinimumHeight(34);
    connect(addGameBtn, &QPushButton::clicked, this, [this]() {
        nav_catalog_->setChecked(true);
        onNavTabChanged(1);
    });
    mgHdr->addWidget(addGameBtn);
    mgLay->addLayout(mgHdr);

    auto* mgScroll = new QScrollArea(myGamesPage);
    mgScroll->setWidgetResizable(true);
    mgScroll->setFrameShape(QFrame::NoFrame);
    my_games_grid_host_ = new QWidget(mgScroll);
    auto* mgHostLay = new QVBoxLayout(my_games_grid_host_);
    mgHostLay->setContentsMargins(0, 0, 0, 0);
    mgHostLay->setSpacing(12);
    my_games_empty_lbl_ = new QLabel("Загрузка списка игр...", my_games_grid_host_);
    my_games_empty_lbl_->setObjectName("mutedLabel");
    mgHostLay->addWidget(my_games_empty_lbl_);

    my_games_grid_ = new QGridLayout();
    my_games_grid_->setSpacing(14);
    my_games_grid_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    mgHostLay->addLayout(my_games_grid_);
    mgHostLay->addStretch();
    mgScroll->setWidget(my_games_grid_host_);
    mgLay->addWidget(mgScroll, 1);
    content_pages_->addWidget(myGamesPage);

    // -------------------------------------------------------------------------
    // CONTENT PAGE 1: Каталог игр (3804+ Games with Search, Filter & Pin)
    // -------------------------------------------------------------------------
    auto* catalogPage = new QWidget(content_pages_);
    auto* catLay = new QVBoxLayout(catalogPage);
    catLay->setContentsMargins(20, 18, 20, 18);
    catLay->setSpacing(12);

    auto* catHdr = new QHBoxLayout();
    auto* catTitle = new QLabel("Каталог игр GearUP", catalogPage);
    catTitle->setObjectName("pageTitle");
    catalog_count_lbl_ = new QLabel("", catalogPage);
    catalog_count_lbl_->setObjectName("mutedLabel");
    catalog_refresh_btn_ = new QPushButton("Обновить каталог", catalogPage);
    catalog_refresh_btn_->setIcon(themed_icon("view-refresh"));
    connect(catalog_refresh_btn_, &QPushButton::clicked, this, &MainWindow::onRefreshGames);
    catHdr->addWidget(catTitle);
    catHdr->addSpacing(10);
    catHdr->addWidget(catalog_count_lbl_, 1);
    catHdr->addWidget(catalog_refresh_btn_);
    catLay->addLayout(catHdr);

    auto* catFilterRow = new QHBoxLayout();
    catFilterRow->setSpacing(10);
    catalog_search_edit_ = new QLineEdit(catalogPage);
    catalog_search_edit_->setPlaceholderText("Поиск по названию (например: Genshin, геншин, Valorant, CS2)...");
    catalog_search_edit_->setClearButtonEnabled(true);
    catalog_search_edit_->setMinimumHeight(34);
    connect(catalog_search_edit_, &QLineEdit::textChanged, this, &MainWindow::onCatalogFilterChanged);

    catalog_type_combo_ = new QComboBox(catalogPage);
    catalog_type_combo_->setMinimumHeight(34);
    catalog_type_combo_->addItem("Только PC", "client");
    catalog_type_combo_->addItem("Все платформы", "all");
    catalog_type_combo_->addItem("Консоли (PS/Xbox/Switch)", "console");
    connect(catalog_type_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onCatalogFilterChanged);

    catFilterRow->addWidget(catalog_search_edit_, 1);
    catFilterRow->addWidget(catalog_type_combo_);
    catLay->addLayout(catFilterRow);

    catalog_list_ = new QListWidget(catalogPage);
    catalog_list_->setIconSize(QSize(28, 28));
    catalog_list_->setSpacing(2);
    connect(catalog_list_, &QListWidget::itemDoubleClicked, this, &MainWindow::onCatalogItemActivated);
    connect(catalog_list_, &QListWidget::itemSelectionChanged, this, [this]() {
        bool has = !catalog_list_->selectedItems().isEmpty();
        catalog_pin_btn_->setEnabled(has);
        catalog_open_btn_->setEnabled(has);
        if (has) {
            std::string gid = catalog_list_->selectedItems().first()->data(Qt::UserRole).toString().toStdString();
            bool pinned = std::find(favorite_gids_.begin(), favorite_gids_.end(), gid) != favorite_gids_.end();
            catalog_pin_btn_->setText(pinned ? "Убрать из «Мои игры»" : "Добавить в «Мои игры»");
        }
    });
    catLay->addWidget(catalog_list_, 1);

    auto* catActRow = new QHBoxLayout();
    catActRow->addStretch();
    catalog_pin_btn_ = new QPushButton("Добавить в «Мои игры»", catalogPage);
    catalog_pin_btn_->setIcon(themed_icon("emblem-favorite", "rating"));
    catalog_pin_btn_->setEnabled(false);
    connect(catalog_pin_btn_, &QPushButton::clicked, this, &MainWindow::onTogglePinSelectedCatalogGame);

    catalog_open_btn_ = new QPushButton("Выбрать и перейти к ускорению", catalogPage);
    catalog_open_btn_->setIcon(themed_icon("media-playback-start"));
    catalog_open_btn_->setEnabled(false);
    connect(catalog_open_btn_, &QPushButton::clicked, this, &MainWindow::onCatalogItemActivated);

    catActRow->addWidget(catalog_pin_btn_);
    catActRow->addWidget(catalog_open_btn_);
    catLay->addLayout(catActRow);
    content_pages_->addWidget(catalogPage);

    // -------------------------------------------------------------------------
    // CONTENT PAGE 2: Ускорение (GearUP Boost Cockpit)
    // -------------------------------------------------------------------------
    auto* boostScroll = new QScrollArea(content_pages_);
    boostScroll->setWidgetResizable(true);
    boostScroll->setFrameShape(QFrame::NoFrame);

    auto* boostPage = new QWidget(boostScroll);
    auto* bpLay = new QVBoxLayout(boostPage);
    bpLay->setContentsMargins(20, 18, 20, 18);
    bpLay->setSpacing(14);

    // --- Hero Banner Card ---
    auto* heroCard = new QFrame(boostPage);
    heroCard->setObjectName("heroCard");
    auto* heroLay = new QHBoxLayout(heroCard);
    heroLay->setContentsMargins(18, 16, 18, 16);
    heroLay->setSpacing(16);

    hero_cover_lbl_ = new QLabel(heroCard);
    hero_cover_lbl_->setFixedSize(88, 88);
    hero_cover_lbl_->setAlignment(Qt::AlignCenter);
    hero_cover_lbl_->setObjectName("heroIconBox");
    heroLay->addWidget(hero_cover_lbl_);

    auto* heroMid = new QVBoxLayout();
    heroMid->setSpacing(5);
    hero_game_title_ = new QLabel("Выберите игру", heroCard);
    hero_game_title_->setObjectName("heroTitle");
    hero_game_sub_ = new QLabel("Откройте «Мои игры» или «Каталог игр» слева", heroCard);
    hero_game_sub_->setObjectName("mutedLabel");
    hero_game_sub_->setWordWrap(true);
    hero_status_pill_ = new QLabel("Отключено", heroCard);
    hero_status_pill_->setObjectName("statusPillOff");
    hero_status_pill_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    heroMid->addWidget(hero_game_title_);
    heroMid->addWidget(hero_game_sub_);
    heroMid->addWidget(hero_status_pill_);
    heroLay->addLayout(heroMid, 1);

    boost_btn_ = new BoostActionButton(heroCard);
    boost_btn_->setText("УСКОРИТЬ");
    boost_btn_->setEnabled(false);
    connect(boost_btn_, &QPushButton::clicked, this, &MainWindow::onToggleBoost);
    heroLay->addWidget(boost_btn_, 0, Qt::AlignVCenter);

    bpLay->addWidget(heroCard);

    // --- Routing, Region & Node Configuration Card ---
    auto* cfgCard = new QFrame(boostPage);
    cfgCard->setObjectName("kdeCard");
    auto* cfgGrid = new QGridLayout(cfgCard);
    cfgGrid->setContentsMargins(16, 14, 16, 14);
    cfgGrid->setHorizontalSpacing(12);
    cfgGrid->setVerticalSpacing(10);

    auto* modeLbl = new QLabel("Режим ускорения:", cfgCard);
    modeLbl->setObjectName("fieldLabel");
    mode_combo_ = new QComboBox(cfgCard);
    mode_combo_->setMinimumHeight(34);
    mode_combo_->addItem("Авто-маршруты игры (все мультиокна и любые лаунчеры • рекомендуется)", "routes");
    mode_combo_->addItem("Весь трафик системы (все окна и приложения)", "global");
    mode_combo_->addItem("Только gearup.slice (ручной запуск через gearup-run / Steam)", "cgroup");
    connect(mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onRoutingModeChanged);

    route_summary_lbl_ = new QLabel("", cfgCard);
    route_summary_lbl_->setObjectName("mutedSmall");
    route_summary_lbl_->setWordWrap(true);

    cfgGrid->addWidget(modeLbl, 0, 0);
    cfgGrid->addWidget(mode_combo_, 0, 1, 1, 3);
    cfgGrid->addWidget(route_summary_lbl_, 1, 1, 1, 3);

    auto* zoneLbl = new QLabel("Регион / сервер:", cfgCard);
    zoneLbl->setObjectName("fieldLabel");
    zone_combo_ = new QComboBox(cfgCard);
    zone_combo_->setMinimumHeight(34);
    connect(zone_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onZoneChanged);
    cfgGrid->addWidget(zoneLbl, 2, 0);
    cfgGrid->addWidget(zone_combo_, 2, 1, 1, 3);

    auto* nodeLbl = new QLabel("Нода GearUP:", cfgCard);
    nodeLbl->setObjectName("fieldLabel");
    node_combo_ = new QComboBox(cfgCard);
    node_combo_->setMinimumHeight(34);
    connect(node_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onNodeSelectionChanged);

    probe_ping_btn_ = new QPushButton("Замерить пинг", cfgCard);
    probe_ping_btn_->setIcon(themed_icon("speedometer", "network-wireless-signal-excellent"));
    probe_ping_btn_->setMinimumHeight(34);
    connect(probe_ping_btn_, &QPushButton::clicked, this, &MainWindow::onProbeNodesPing);

    refresh_nodes_btn_ = new QPushButton("Обновить", cfgCard);
    refresh_nodes_btn_->setIcon(themed_icon("view-refresh"));
    refresh_nodes_btn_->setMinimumHeight(34);
    connect(refresh_nodes_btn_, &QPushButton::clicked, this, &MainWindow::onRefreshNodes);

    cfgGrid->addWidget(nodeLbl, 3, 0);
    cfgGrid->addWidget(node_combo_, 3, 1);
    cfgGrid->addWidget(probe_ping_btn_, 3, 2);
    cfgGrid->addWidget(refresh_nodes_btn_, 3, 3);

    auto* filterLbl = new QLabel("Фильтр нод:", cfgCard);
    filterLbl->setObjectName("mutedSmall");
    node_filter_edit_ = new QLineEdit(cfgCard);
    node_filter_edit_->setPlaceholderText("Фильтр по городу/стране (например: Moscow, Frankfurt, Russia, Germany)...");
    node_filter_edit_->setClearButtonEnabled(true);
    node_filter_edit_->setMinimumHeight(30);
    connect(node_filter_edit_, &QLineEdit::textChanged, this, &MainWindow::onNodeFilterChanged);
    cfgGrid->addWidget(filterLbl, 4, 0);
    cfgGrid->addWidget(node_filter_edit_, 4, 1, 1, 3);
    cfgGrid->setColumnStretch(1, 1);

    bpLay->addWidget(cfgCard);

    // --- Live Monitoring Row (Ping Graph + Traffic KPI Tiles) ---
    auto* monRow = new QHBoxLayout();
    monRow->setSpacing(14);

    // Left: Ping & Stability
    auto* pingCard = new QFrame(boostPage);
    pingCard->setObjectName("kdeCard");
    auto* pingLay = new QVBoxLayout(pingCard);
    pingLay->setContentsMargins(16, 14, 16, 14);
    pingLay->setSpacing(8);

    auto* pingHdr = new QHBoxLayout();
    auto* pingCardTitle = new QLabel("Пинг и стабильность", pingCard);
    pingCardTitle->setObjectName("cardTitle");
    ping_big_lbl_ = new QLabel("-- ms", pingCard);
    ping_big_lbl_->setObjectName("pingBig");
    pingHdr->addWidget(pingCardTitle);
    pingHdr->addStretch();
    pingHdr->addWidget(ping_big_lbl_);
    pingLay->addLayout(pingHdr);

    ping_detail_lbl_ = new QLabel("Выберите ноду для замера задержки", pingCard);
    ping_detail_lbl_->setObjectName("mutedSmall");
    pingLay->addWidget(ping_detail_lbl_);

    ping_graph_ = new PingGraphWidget(pingCard);
    pingLay->addWidget(ping_graph_, 1);
    monRow->addWidget(pingCard, 6);

    // Right: Live Traffic Telemetry (2x2 tiles)
    auto* trafCard = new QFrame(boostPage);
    trafCard->setObjectName("kdeCard");
    auto* trafLay = new QVBoxLayout(trafCard);
    trafLay->setContentsMargins(16, 14, 16, 14);
    trafLay->setSpacing(10);

    auto* trafTitle = new QLabel("Живой трафик через туннель", trafCard);
    trafTitle->setObjectName("cardTitle");
    trafLay->addWidget(trafTitle);

    auto* tilesGrid = new QGridLayout();
    tilesGrid->setSpacing(10);

    auto makeTile = [&](const QString& label, const QString& initVal, QLabel*& outVal) {
        auto* tile = new QFrame(trafCard);
        tile->setObjectName("metricTile");
        auto* tl = new QVBoxLayout(tile);
        tl->setContentsMargins(12, 10, 12, 10);
        tl->setSpacing(4);
        auto* k = new QLabel(label, tile);
        k->setObjectName("mutedSmall");
        outVal = new QLabel(initVal, tile);
        outVal->setObjectName("metricVal");
        tl->addWidget(k);
        tl->addWidget(outVal);
        return tile;
    };

    tilesGrid->addWidget(makeTile("TCP соединения", "0 актив / 0", metric_tcp_val_), 0, 0);
    tilesGrid->addWidget(makeTile("UDP потоки (окна)", "0 сессий", metric_udp_val_), 0, 1);
    tilesGrid->addWidget(makeTile("Отправлено ↑", "0 B", metric_tx_val_), 1, 0);
    tilesGrid->addWidget(makeTile("Получено ↓", "0 B", metric_rx_val_), 1, 1);
    trafLay->addLayout(tilesGrid, 1);

    monRow->addWidget(trafCard, 5);
    bpLay->addLayout(monRow);

    // --- Optional Compact Launcher Helper Bar ---
    auto* launchCard = new QFrame(boostPage);
    launchCard->setObjectName("kdeCard");
    auto* lcl = new QHBoxLayout(launchCard);
    lcl->setContentsMargins(14, 10, 14, 10);
    lcl->setSpacing(8);

    auto* launchHint = new QLabel("Запуск в gearup.slice:", launchCard);
    launchHint->setObjectName("mutedSmall");
    custom_game_edit_ = new QLineEdit(launchCard);
    custom_game_edit_->setPlaceholderText("Не нужен в режиме «Авто-маршруты» — только для ручного запуска лаунчера...");
    custom_game_edit_->setMinimumHeight(30);
    browse_game_btn_ = new QPushButton("Обзор...", launchCard);
    browse_game_btn_->setIcon(themed_icon("folder-open"));
    connect(browse_game_btn_, &QPushButton::clicked, this, &MainWindow::onBrowseCustomGame);
    launch_custom_btn_ = new QPushButton("Запустить", launchCard);
    launch_custom_btn_->setIcon(themed_icon("media-playback-start"));
    connect(launch_custom_btn_, &QPushButton::clicked, this, &MainWindow::onLaunchCustomGame);
    copy_steam_btn_ = new QPushButton("Steam %command%", launchCard);
    copy_steam_btn_->setIcon(themed_icon("edit-copy"));
    connect(copy_steam_btn_, &QPushButton::clicked, this, &MainWindow::onCopySteamOptions);

    lcl->addWidget(launchHint);
    lcl->addWidget(custom_game_edit_, 1);
    lcl->addWidget(browse_game_btn_);
    lcl->addWidget(launch_custom_btn_);
    lcl->addWidget(copy_steam_btn_);
    bpLay->addWidget(launchCard);
    bpLay->addStretch();

    boostScroll->setWidget(boostPage);
    content_pages_->addWidget(boostScroll);

    // -------------------------------------------------------------------------
    // CONTENT PAGE 3: Журнал и сеть (Diagnostics & Logs)
    // -------------------------------------------------------------------------
    auto* logsPage = new QWidget(content_pages_);
    auto* logLay = new QVBoxLayout(logsPage);
    logLay->setContentsMargins(20, 18, 20, 18);
    logLay->setSpacing(12);

    auto* logHdr = new QHBoxLayout();
    auto* logTitle = new QLabel("Журнал и диагностика сети", logsPage);
    logTitle->setObjectName("pageTitle");
    test_conn_btn_ = new QPushButton("Тест Control Plane", logsPage);
    test_conn_btn_->setIcon(themed_icon("network-connect"));
    connect(test_conn_btn_, &QPushButton::clicked, this, &MainWindow::onTestHandshake);

    auto* copyLogBtn = new QPushButton("Копировать", logsPage);
    copyLogBtn->setIcon(themed_icon("edit-copy"));
    connect(copyLogBtn, &QPushButton::clicked, this, [this]() {
        if (auto* cb = QApplication::clipboard()) cb->setText(log_view_->toPlainText());
    });
    auto* clearLogBtn = new QPushButton("Очистить", logsPage);
    clearLogBtn->setIcon(themed_icon("edit-clear"));
    connect(clearLogBtn, &QPushButton::clicked, this, [this]() { log_view_->clear(); });

    logHdr->addWidget(logTitle, 1);
    logHdr->addWidget(test_conn_btn_);
    logHdr->addWidget(copyLogBtn);
    logHdr->addWidget(clearLogBtn);
    logLay->addLayout(logHdr);

    net_diag_lbl_ = new QLabel("Маршруты игры ещё не загружены.", logsPage);
    net_diag_lbl_->setObjectName("mutedLabel");
    net_diag_lbl_->setWordWrap(true);
    logLay->addWidget(net_diag_lbl_);

    log_view_ = new QPlainTextEdit(logsPage);
    log_view_->setReadOnly(true);
    log_view_->setMaximumBlockCount(1500);
    log_view_->setObjectName("logView");
    logLay->addWidget(log_view_, 1);
    content_pages_->addWidget(logsPage);

    content_pages_->setCurrentIndex(2);
    shellLayout->addWidget(content_pages_, 1);
    root_pages_->addWidget(shellPage);

    setCentralWidget(root_pages_);
}

void MainWindow::setupTray() {
    if (!QSystemTrayIcon::isSystemTrayAvailable()) return;
    tray_icon_ = new QSystemTrayIcon(QApplication::windowIcon(), this);
    tray_icon_->setToolTip("GearUP Linux — отключено");

    auto* menu = new QMenu(this);
    auto* showAct = menu->addAction(themed_icon("window-restore"), "Показать GearUP Linux");
    connect(showAct, &QAction::triggered, this, [this]() {
        showNormal();
        raise();
        activateWindow();
    });
    tray_stop_action_ = menu->addAction(themed_icon("media-playback-stop"), "Остановить ускорение");
    tray_stop_action_->setEnabled(false);
    connect(tray_stop_action_, &QAction::triggered, this, [this]() {
        if (boost_proc_ && boost_proc_->state() != QProcess::NotRunning) {
            stopBoostProcess(false);
        }
    });
    menu->addSeparator();
    auto* quitAct = menu->addAction(themed_icon("application-exit"), "Выход");
    connect(quitAct, &QAction::triggered, this, &MainWindow::onQuitFromTray);

    tray_icon_->setContextMenu(menu);
    connect(tray_icon_, &QSystemTrayIcon::activated, this, &MainWindow::onTrayActivated);
    tray_icon_->show();
}

void MainWindow::applyNativeKdeTheme() {
    // Derive EVERY surface/border/accent directly from the active KDE Plasma QPalette (Breeze Dark / Light)
    // so native Breeze widgets (QComboBox, QScrollBar, QPushButton, QLineEdit, menus) keep native Plasma rendering!
    const QPalette pal = QApplication::palette();
    const QColor win = pal.color(QPalette::Window);
    const QColor base = pal.color(QPalette::Base);
    const QColor alt = pal.color(QPalette::AlternateBase);
    const QColor text = pal.color(QPalette::WindowText);
    const QColor mid = pal.color(QPalette::Mid);
    const QColor hi = pal.color(QPalette::Highlight);
    const QColor hiText = pal.color(QPalette::HighlightedText);
    const bool dark = win.lightness() < 128;

    const QColor sidebarBg = dark ? base.darker(108) : alt;
    const QColor cardBg = dark ? alt : base;
    const QColor tileBg = dark ? base : win.lighter(102);
    const QColor border = mid;
    const QColor muted = dark ? text.darker(145) : text.lighter(165);

    QString css = QString(R"(
        QFrame#sidebar {
            background-color: %1;
            border-right: 1px solid %2;
        }
        QFrame#kdeCard {
            background-color: %3;
            border: 1px solid %2;
            border-radius: 10px;
        }
        QFrame#heroCard {
            background-color: %3;
            border: 1px solid %4;
            border-radius: 12px;
        }
        QFrame#metricTile {
            background-color: %5;
            border: 1px solid %2;
            border-radius: 8px;
        }
        QFrame#kdeDivider {
            background-color: %2;
            max-height: 1px;
            border: none;
        }
        QLabel#brandTitle {
            font-size: 16px;
            font-weight: 700;
            background: transparent;
        }
        QLabel#pageTitle {
            font-size: 20px;
            font-weight: 700;
            background: transparent;
        }
        QLabel#heroTitle {
            font-size: 18px;
            font-weight: 700;
            background: transparent;
        }
        QLabel#cardTitle {
            font-size: 14px;
            font-weight: 600;
            background: transparent;
        }
        QLabel#fieldLabel {
            font-weight: 600;
            background: transparent;
        }
        QLabel#mutedLabel {
            color: %6;
            background: transparent;
        }
        QLabel#mutedSmall {
            color: %6;
            font-size: 11px;
            background: transparent;
        }
        QLabel#accentLabel {
            color: #17d19a;
            font-weight: 600;
            background: transparent;
        }
        QLabel#pingBig {
            font-size: 22px;
            font-weight: 700;
            color: #17d19a;
            background: transparent;
        }
        QLabel#metricVal {
            font-size: 15px;
            font-weight: 700;
            background: transparent;
        }
        QLabel#heroIconBox {
            background-color: %5;
            border: 1px solid %2;
            border-radius: 12px;
        }
        QLabel#vipBadge {
            background-color: rgba(20, 198, 148, 38);
            color: #17d19a;
            border: 1px solid rgba(20, 198, 148, 120);
            border-radius: 10px;
            padding: 3px 8px;
            font-size: 11px;
            font-weight: 600;
        }
        QLabel#vipBadgeOff {
            background-color: %5;
            color: %6;
            border: 1px solid %2;
            border-radius: 10px;
            padding: 3px 8px;
            font-size: 11px;
        }
        QLabel#statusPillOn {
            background-color: rgba(20, 198, 148, 38);
            color: #17d19a;
            border: 1px solid rgba(20, 198, 148, 130);
            border-radius: 10px;
            padding: 3px 10px;
            font-size: 12px;
            font-weight: 600;
        }
        QLabel#statusPillBusy {
            background-color: rgba(240, 175, 50, 38);
            color: #f0af32;
            border: 1px solid rgba(240, 175, 50, 130);
            border-radius: 10px;
            padding: 3px 10px;
            font-size: 12px;
            font-weight: 600;
        }
        QLabel#statusPillOff {
            background-color: %5;
            color: %6;
            border: 1px solid %2;
            border-radius: 10px;
            padding: 3px 10px;
            font-size: 12px;
        }
        QToolButton#navBtn {
            border: 1px solid transparent;
            border-radius: 8px;
            padding: 6px 10px;
            text-align: left;
            font-weight: 600;
            background: transparent;
        }
        QToolButton#navBtn:hover {
            background-color: %7;
        }
        QToolButton#navBtn:checked {
            background-color: %8;
            color: %9;
            border: 1px solid %4;
        }
        QPlainTextEdit#logView {
            font-family: "JetBrains Mono", "Hack", "Noto Sans Mono", monospace;
            font-size: 11px;
        }
    )")
                      .arg(sidebarBg.name())
                      .arg(rgba_css(border, dark ? 110 : 140))
                      .arg(cardBg.name())
                      .arg(rgba_css(hi, 170))
                      .arg(tileBg.name())
                      .arg(muted.name())
                      .arg(rgba_css(hi, 32))
                      .arg(rgba_css(hi, dark ? 75 : 50))
                      .arg(dark ? text.name() : hiText.name());

    setStyleSheet(css);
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
    if (auto* v = j->find("routing_mode")) {
        std::string m = v->as_string();
        if (m == "routes" || m == "global" || m == "cgroup") routing_mode_ = m;
    }
    if (auto* v = j->find("custom_game")) custom_game_edit_->setText(QString::fromStdString(v->as_string()));
    if (auto* fav = j->find("favorites"); fav && fav->is_array()) {
        favorite_gids_.clear();
        for (const auto& item : fav->as_array()) {
            std::string g = item.as_string();
            if (!g.empty() && std::find(favorite_gids_.begin(), favorite_gids_.end(), g) == favorite_gids_.end()) {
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
    std::filesystem::path p(uiPrefsPath().toStdString());
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    JsonValue j = JsonValue::object();
    j["last_gid"] = selected_gid_;
    j["last_sid"] = selected_sid_;
    j["routing_mode"] = routing_mode_;
    j["custom_game"] = custom_game_edit_ ? custom_game_edit_->text().toStdString() : "";
    JsonValue::Array favs;
    for (const auto& g : favorite_gids_) favs.emplace_back(g);
    j["favorites"] = std::move(favs);
    std::ofstream ofs(p, std::ios::trunc);
    if (ofs) ofs << j.dump(2) << "\n";
}

void MainWindow::refreshAccountHeader() {
    bool logged_in = !session_.phone_uid.empty() && !session_.token.empty();
    if (logged_in) {
        QString label = !session_.nickname.empty()
                            ? QString::fromStdString(session_.nickname)
                            : QString::fromStdString(session_.phone_uid);
        sidebar_user_label_->setText(label);
        if (session_.vip > 0) {
            QString vipTxt = "VIP активен";
            if (session_.expire_time > 0) {
                QDateTime dt = (session_.expire_time > 100000000000LL)
                                   ? QDateTime::fromMSecsSinceEpoch(session_.expire_time)
                                   : QDateTime::fromSecsSinceEpoch(session_.expire_time);
                vipTxt = "VIP до " + dt.toString("dd.MM.yyyy");
            }
            sidebar_vip_badge_->setText(vipTxt);
            sidebar_vip_badge_->setObjectName("vipBadge");
        } else {
            sidebar_vip_badge_->setText("Бесплатный аккаунт");
            sidebar_vip_badge_->setObjectName("vipBadgeOff");
        }
        sidebar_account_btn_->setText("Сменить");
        sidebar_logout_btn_->setVisible(true);
    } else {
        sidebar_user_label_->setText("Не выполнен вход");
        sidebar_vip_badge_->setText("Гость");
        sidebar_vip_badge_->setObjectName("vipBadgeOff");
        sidebar_account_btn_->setText("Войти");
        sidebar_logout_btn_->setVisible(false);
    }
    sidebar_vip_badge_->style()->unpolish(sidebar_vip_badge_);
    sidebar_vip_badge_->style()->polish(sidebar_vip_badge_);
}

void MainWindow::appendLog(const QString& line) {
    QString ts = QDateTime::currentDateTime().toString("HH:mm:ss");
    log_view_->appendPlainText(QString("[%1] %2").arg(ts, line));
}

void MainWindow::onNavTabChanged(int index) {
    if (index >= 0 && index < content_pages_->count()) {
        content_pages_->setCurrentIndex(index);
    }
}

void MainWindow::onShowLoginPage() {
    root_pages_->setCurrentIndex(0);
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
                          .arg(code).arg(reg).arg(ctrl.client_version());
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

        if (cancel_oauth_.load() || shutting_down_.load()) return;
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
            back_to_app_btn_->setVisible(true);
            refreshAccountHeader();
            root_pages_->setCurrentIndex(1);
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
            back_to_app_btn_->setVisible(true);
            refreshAccountHeader();
            root_pages_->setCurrentIndex(1);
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
    session_.channel.clear();
    session_.nickname.clear();
    session_.vip = 0;
    session_.expire_time = 0;
    session_.save();
    all_games_.clear();
    catalog_list_->clear();
    zone_combo_->clear();
    node_combo_->clear();
    back_to_app_btn_->setVisible(false);
    refreshAccountHeader();
    root_pages_->setCurrentIndex(0);
    appendLog("[auth] Вы вышли из локальной сессии.");
}

void MainWindow::onRefreshGames() {
    if (session_.phone_uid.empty() || session_.token.empty()) {
        root_pages_->setCurrentIndex(0);
        return;
    }
    catalog_refresh_btn_->setEnabled(false);
    appendLog("[games] Запрашиваю каталог игр (cmd=95539)...");
    SavedSession snap = session_;
    runInBackground([this, snap]() mutable {
        ControlClient ctrl;
        std::string err;
        if (!ensure_auth_in_worker(ctrl, snap, &err)) {
            QMetaObject::invokeMethod(this, [this, err]() {
                catalog_refresh_btn_->setEnabled(true);
                appendLog("[games] " + QString::fromStdString(err));
            }, Qt::QueuedConnection);
            return;
        }
        auto games = ctrl.get_game_list(&err);
        std::string region = ctrl.ip_region();
        QMetaObject::invokeMethod(this, [this, snap, games, region, err]() {
            catalog_refresh_btn_->setEnabled(true);
            session_ = snap;
            if (!region.empty()) current_ip_region_ = region;
            refreshAccountHeader();
            if (!games) {
                appendLog("[games] Ошибка загрузки: " + QString::fromStdString(err));
                return;
            }
            all_games_ = *games;
            nav_catalog_->setText(QString("  Каталог (%1)").arg(all_games_.size()));
            appendLog(QString("[games] Загружено игр: %1").arg(all_games_.size()));

            // Auto-pin Genshin Impact on first launch if favorites are empty
            if (favorite_gids_.empty() && findGameByGid(kDefaultGenshinGid) != nullptr) {
                favorite_gids_.push_back(kDefaultGenshinGid);
                saveUiPrefs();
            }
            if (selected_gid_.empty() && !favorite_gids_.empty()) {
                selected_gid_ = favorite_gids_.front();
            }

            rebuildMyGamesGrid();
            repopulateCatalogList();
            if (!selected_gid_.empty() && findGameByGid(selected_gid_) != nullptr) {
                onSelectGameByGid(QString::fromStdString(selected_gid_), false, false);
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::rebuildMyGamesGrid() {
    for (auto* card : my_game_cards_) {
        my_games_grid_->removeWidget(card);
        card->deleteLater();
    }
    my_game_cards_.clear();

    if (all_games_.empty()) {
        my_games_empty_lbl_->setText("Каталог игр ещё загружается...");
        my_games_empty_lbl_->setVisible(true);
        return;
    }

    int col = 0;
    int row = 0;
    const int cols = 3;
    for (const auto& gid : favorite_gids_) {
        const GameEntry* g = findGameByGid(gid);
        if (!g) continue;
        QString artUrl = pick_game_art_url(*g);
        bool isSel = (g->gid == selected_gid_);
        bool isBoost = isSel && (boost_active_ || boost_starting_);
        auto* card = new GameCardWidget(
            QString::fromStdString(g->gid),
            QString::fromStdString(g->name),
            QString::fromStdString(g->subname),
            artUrl,
            isSel,
            isBoost,
            my_games_grid_host_);
        if (!artUrl.isEmpty()) {
            QPixmap cached = art_cache_->getOrFetch(artUrl);
            if (!cached.isNull()) card->setCoverPixmap(cached);
        }
        connect(card, &GameCardWidget::openRequested, this, [this](const QString& id) {
            onSelectGameByGid(id, true, false);
        });
        connect(card, &GameCardWidget::quickBoostRequested, this, [this](const QString& id) {
            if (id.toStdString() == selected_gid_ && !current_nodes_.empty() && !boost_active_ && !boost_starting_) {
                nav_boost_->setChecked(true);
                onNavTabChanged(2);
                onToggleBoost();
            } else {
                onSelectGameByGid(id, true, !boost_active_ && !boost_starting_);
            }
        });
        connect(card, &GameCardWidget::removeRequested, this, &MainWindow::onRemoveFavorite);
        my_games_grid_->addWidget(card, row, col);
        my_game_cards_.push_back(card);
        if (++col >= cols) {
            col = 0;
            ++row;
        }
    }

    if (my_game_cards_.empty()) {
        my_games_empty_lbl_->setText("Пока нет закреплённых игр. Нажмите «Добавить игру из каталога» сверху.");
        my_games_empty_lbl_->setVisible(true);
    } else {
        my_games_empty_lbl_->setVisible(false);
    }
}

void MainWindow::repopulateCatalogList() {
    QString q = catalog_search_edit_->text().trimmed().toLower();
    QString typeFilter = catalog_type_combo_->currentData().toString();

    catalog_list_->blockSignals(true);
    catalog_list_->clear();

    int shown = 0;
    int totalMatched = 0;
    const QIcon fallbackIcon = themed_icon("applications-games");

    for (const auto& g : all_games_) {
        if (typeFilter == "client" && g.type != "client") continue;
        if (typeFilter == "console" && g.type == "client") continue;

        QString name = QString::fromStdString(g.name);
        QString sub = QString::fromStdString(g.subname);
        QString skey = QString::fromStdString(g.search_key);
        QString sstr = QString::fromStdString(g.search_string);
        QString gid = QString::fromStdString(g.gid);

        if (!q.isEmpty()) {
            QString hay = (name + " " + sub + " " + skey + " " + sstr + " " + gid).toLower();
            if (!hay.contains(q)) continue;
        }
        ++totalMatched;
        if (shown >= 250 && q.isEmpty()) continue;

        bool pinned = std::find(favorite_gids_.begin(), favorite_gids_.end(), g.gid) != favorite_gids_.end();
        QString label = sub.isEmpty() ? name : QString("%1  —  %2").arg(name, sub);
        if (pinned) label = "★  " + label;

        auto* item = new QListWidgetItem(label, catalog_list_);
        item->setData(Qt::UserRole, gid);
        QString iconUrl = pick_game_icon_url(g);
        item->setData(Qt::UserRole + 1, iconUrl);

        QPixmap pix = (!iconUrl.isEmpty() && shown < 60) ? art_cache_->getOrFetch(iconUrl) : QPixmap();
        if (!pix.isNull()) {
            item->setIcon(QIcon(ArtCache::roundedPixmap(pix, QSize(28, 28), 6)));
        } else {
            item->setIcon(fallbackIcon);
        }
        ++shown;
    }

    catalog_list_->blockSignals(false);
    catalog_count_lbl_->setText(QString("Показано %1 из %2 совпадений").arg(shown).arg(totalMatched));
}

void MainWindow::onCatalogFilterChanged() {
    repopulateCatalogList();
}

void MainWindow::onCatalogItemActivated() {
    auto items = catalog_list_->selectedItems();
    if (items.isEmpty()) return;
    QString gid = items.first()->data(Qt::UserRole).toString();
    onSelectGameByGid(gid, true, false);
}

void MainWindow::onTogglePinSelectedCatalogGame() {
    auto items = catalog_list_->selectedItems();
    if (items.isEmpty()) return;
    std::string gid = items.first()->data(Qt::UserRole).toString().toStdString();
    auto it = std::find(favorite_gids_.begin(), favorite_gids_.end(), gid);
    if (it != favorite_gids_.end()) {
        favorite_gids_.erase(it);
    } else {
        favorite_gids_.insert(favorite_gids_.begin(), gid);
    }
    saveUiPrefs();
    rebuildMyGamesGrid();
    repopulateCatalogList();
}

void MainWindow::onRemoveFavorite(const QString& gid) {
    std::string gs = gid.toStdString();
    favorite_gids_.erase(std::remove(favorite_gids_.begin(), favorite_gids_.end(), gs), favorite_gids_.end());
    saveUiPrefs();
    rebuildMyGamesGrid();
    repopulateCatalogList();
}

void MainWindow::refreshHeroBanner() {
    const GameEntry* g = findGameByGid(selected_gid_);
    if (!g) {
        hero_game_title_->setText("Выберите игру");
        hero_game_sub_->setText("Откройте «Мои игры» или «Каталог игр» слева");
        hero_cover_lbl_->setPixmap(QApplication::windowIcon().pixmap(48, 48));
        return;
    }

    hero_game_title_->setText(QString::fromStdString(g->name));
    QString sub = g->subname.empty() ? QString("gid: %1").arg(QString::fromStdString(g->gid))
                                     : QString("%1 • gid: %2").arg(QString::fromStdString(g->subname),
                                                                   QString::fromStdString(g->gid));
    hero_game_sub_->setText(sub);

    QString artUrl = pick_game_art_url(*g);
    QPixmap pix = !artUrl.isEmpty() ? art_cache_->getOrFetch(artUrl) : QPixmap();
    if (!pix.isNull()) {
        hero_cover_lbl_->setPixmap(ArtCache::roundedPixmap(pix, QSize(86, 86), 10));
    } else {
        hero_cover_lbl_->setPixmap(QApplication::windowIcon().pixmap(48, 48));
    }
}

void MainWindow::updateRouteSummaryLabel() {
    QString mode = currentRoutingModeKey();
    if (mode == "routes") {
        if (!current_vpn_cidrs_.empty()) {
            route_summary_lbl_->setText(
                QString("Готово для мультиокон: %1 подсетей игры (+ %2 исключений) — браузер и Discord идут напрямую, все окна игры из любого лаунчера ускоряются автоматически.")
                    .arg(current_vpn_cidrs_.size())
                    .arg(current_bypass_cidrs_.size()));
        } else {
            route_summary_lbl_->setText(
                "Для выбранной игры сервер не вернул route_table — используйте режим «Весь трафик системы» или «Только gearup.slice».");
        }
    } else if (mode == "global") {
        route_summary_lbl_->setText(
            "Весь IPv4-трафик всех твоих окон и приложений (включая все мультиокна и лаунчеры) пойдёт через выбранную ноду GearUP.");
    } else {
        route_summary_lbl_->setText(
            "Ускоряются только процессы внутри cgroup gearup.slice (запущенные через gearup-run или поле запуска внизу).");
    }

    net_diag_lbl_->setText(
        QString("Активный режим: %1 • Подсетей route_table: %2 VPN / %3 bypass • Игровой ориентир: %4 • Регион входа: %5")
            .arg(mode)
            .arg(current_vpn_cidrs_.size())
            .arg(current_bypass_cidrs_.size())
            .arg(current_game_ping_ip_.empty() ? QString("—") : QString::fromStdString(current_game_ping_ip_))
            .arg(current_ip_region_.empty() ? QString("auto") : QString::fromStdString(current_ip_region_)));
}

void MainWindow::onSelectGameByGid(const QString& gid, bool switch_to_boost, bool auto_boost) {
    if (boost_active_ || boost_starting_) {
        if (switch_to_boost) {
            nav_boost_->setChecked(true);
            onNavTabChanged(2);
        }
        return;
    }

    std::string gid_s = gid.toStdString();
    const GameEntry* g = findGameByGid(gid_s);
    selected_gid_ = gid_s;
    selected_game_name_ = g ? g->name : gid_s;
    pending_auto_boost_ = auto_boost;

    // Auto-pin selected game into "My Games" if not already present
    if (g && std::find(favorite_gids_.begin(), favorite_gids_.end(), gid_s) == favorite_gids_.end()) {
        favorite_gids_.insert(favorite_gids_.begin(), gid_s);
    }
    saveUiPrefs();
    refreshHeroBanner();
    rebuildMyGamesGrid();

    if (switch_to_boost) {
        nav_boost_->setChecked(true);
        onNavTabChanged(2);
    }

    zone_combo_->blockSignals(true);
    zone_combo_->clear();
    zone_combo_->addItem("Загрузка регионов...");
    zone_combo_->blockSignals(false);
    node_combo_->clear();
    boost_btn_->setEnabled(false);
    ping_graph_->clearSamples();
    ping_big_lbl_->setText("-- ms");

    uint64_t req_id = ++active_zone_req_;
    SavedSession snap = session_;
    appendLog(QString("[zones] Загружаю регионы для %1 (gid=%2)...").arg(
        QString::fromStdString(selected_game_name_), gid));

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

void MainWindow::onRoutingModeChanged(int) {
    routing_mode_ = currentRoutingModeKey().toStdString();
    saveUiPrefs();
    updateRouteSummaryLabel();
}

void MainWindow::repopulateNodeCombo() {
    QString q = node_filter_edit_->text().trimmed().toLower();
    std::string prevId;
    if (const auto* cur = currentSelectedNode()) prevId = cur->id;

    node_combo_->blockSignals(true);
    node_combo_->clear();
    filtered_node_indices_.clear();

    const std::string reg_suffix = current_ip_region_.empty() ? std::string() : (", " + current_ip_region_);
    auto is_local_ingress = [&](const RelayNode& n) {
        return !reg_suffix.empty() && n.ingress_name.size() >= reg_suffix.size() &&
               n.ingress_name.compare(n.ingress_name.size() - reg_suffix.size(),
                                      reg_suffix.size(), reg_suffix) == 0;
    };

    int restoreIdx = 0;
    for (std::size_t i = 0; i < current_nodes_.size(); ++i) {
        const auto& n = current_nodes_[i];
        QString name = QString::fromStdString(n.name.empty() ? n.ip : n.name);
        QString loc = QString::fromStdString(n.location);
        QString ip = QString::fromStdString(n.ip);

        if (!q.isEmpty()) {
            QString hay = (name + " " + loc + " " + ip).toLower();
            if (!hay.contains(q)) continue;
        }

        QString prefix = is_local_ingress(n) ? "★ " : "";
        QString txt = QString("%1%2").arg(prefix, name);
        if (!loc.isEmpty()) txt += QString("  (%1)").arg(loc);

        auto mit = measured_node_rtt_.find(n.id);
        if (mit != measured_node_rtt_.end() && mit->second >= 0) {
            int totalEst = (n.rtt >= 0) ? (mit->second + static_cast<int>(n.rtt)) : mit->second;
            txt += QString("  • ~%1 ms (вход %2 + трасса %3)").arg(totalEst).arg(mit->second).arg(std::max<int64_t>(0, n.rtt));
        } else if (n.rtt >= 0) {
            txt += QString("  • трасса %1 ms").arg(n.rtt);
        }
        txt += QString("  [%1:%2]").arg(ip).arg(n.port);

        if (!prevId.empty() && n.id == prevId) {
            restoreIdx = static_cast<int>(filtered_node_indices_.size());
        }
        filtered_node_indices_.push_back(static_cast<int>(i));
        node_combo_->addItem(txt);
    }

    if (!filtered_node_indices_.empty()) {
        node_combo_->setCurrentIndex(restoreIdx);
    }
    node_combo_->blockSignals(false);
    boost_btn_->setEnabled(!filtered_node_indices_.empty() && !boost_starting_);
    onNodeSelectionChanged(node_combo_->currentIndex());
}

void MainWindow::onNodeFilterChanged(const QString&) {
    repopulateNodeCombo();
}

void MainWindow::onNodeSelectionChanged(int) {
    ping_graph_->clearSamples();
    if (const auto* n = currentSelectedNode()) {
        ping_graph_->setSubtitle(QString("Замер задержки до %1...").arg(QString::fromStdString(n->ip)));
        if (!smoke_test_) onPingTimerTick();
    }
}

void MainWindow::onRefreshNodes() {
    if (selected_gid_.empty() || selected_sid_.empty()) return;
    node_combo_->blockSignals(true);
    node_combo_->clear();
    node_combo_->addItem("Загрузка нод и маршрутов...");
    node_combo_->blockSignals(false);
    boost_btn_->setEnabled(false);

    uint64_t req_id = ++active_node_req_;
    SavedSession snap = session_;
    std::string gid_s = selected_gid_;
    std::string sid_s = selected_sid_;
    appendLog(QString("[nodes] Запрашиваю ноды и route_table (gid=%1, sid=%2)...").arg(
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
            current_nodes_.clear();
            measured_node_rtt_.clear();
            current_vpn_cidrs_.clear();
            current_bypass_cidrs_.clear();
            current_game_ping_ip_.clear();
            current_game_ping_port_ = 0;

            if (!res || res->nodes.empty()) {
                node_combo_->clear();
                node_combo_->addItem("(ноды недоступны)");
                appendLog("[nodes] Не удалось получить ноды: " + QString::fromStdString(err));
                pending_auto_boost_ = false;
                updateRouteSummaryLabel();
                return;
            }

            if (!region.empty()) current_ip_region_ = region;
            current_vpn_cidrs_ = res->vpn_cidrs;
            current_bypass_cidrs_ = res->bypass_cidrs;
            current_game_ping_ip_ = res->game_ping_ip;
            current_game_ping_port_ = res->game_ping_port;

            const std::string reg_suffix = current_ip_region_.empty() ? std::string() : (", " + current_ip_region_);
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

            appendLog(QString("[nodes] Загружено tun2proxy-нод: %1 • route_table: %2 VPN / %3 bypass (регион входа: %4)")
                          .arg(current_nodes_.size())
                          .arg(current_vpn_cidrs_.size())
                          .arg(current_bypass_cidrs_.size())
                          .arg(current_ip_region_.empty() ? QString("auto") : QString::fromStdString(current_ip_region_)));

            repopulateNodeCombo();
            updateRouteSummaryLabel();

            if (pending_auto_boost_) {
                pending_auto_boost_ = false;
                if (!boost_active_ && !boost_starting_ && boost_btn_->isEnabled()) {
                    onToggleBoost();
                }
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onProbeNodesPing() {
    if (current_nodes_.empty()) return;
    probe_ping_btn_->setEnabled(false);
    probe_ping_btn_->setText("Замер...");

    // Snapshot top 12 visible nodes
    std::vector<RelayNode> sample;
    for (std::size_t i = 0; i < std::min<std::size_t>(12, filtered_node_indices_.size()); ++i) {
        sample.push_back(current_nodes_[static_cast<std::size_t>(filtered_node_indices_[i])]);
    }
    appendLog(QString("[ping] Замеряю реальный TCP RTT до топ-%1 нод...").arg(sample.size()));

    runInBackground([this, sample]() {
        std::vector<std::pair<std::string, int>> results(sample.size());
        std::vector<std::thread> workers;
        workers.reserve(sample.size());
        for (std::size_t i = 0; i < sample.size(); ++i) {
            workers.emplace_back([&, i]() {
                int ms = measure_tcp_rtt_ms(sample[i].ip, sample[i].port, 1500);
                results[i] = {sample[i].id, ms};
            });
        }
        for (auto& t : workers) t.join();

        QMetaObject::invokeMethod(this, [this, results]() {
            int okCount = 0;
            for (const auto& [id, ms] : results) {
                if (ms >= 0) {
                    measured_node_rtt_[id] = ms;
                    ++okCount;
                }
            }
            probe_ping_btn_->setEnabled(true);
            probe_ping_btn_->setText("Замерить пинг");
            appendLog(QString("[ping] Замер завершён (%1/%2 нод ответили).").arg(okCount).arg(results.size()));
            repopulateNodeCombo();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onPingTimerTick() {
    if (shutting_down_.load() || smoke_test_) return;
    // Probe only when Boost cockpit is visible or boost is active
    if (!boost_active_ && (root_pages_->currentIndex() != 1 || content_pages_->currentIndex() != 2)) return;

    const auto* node = currentSelectedNode();
    if (!node || node->ip.empty() || node->port == 0) return;

    bool expected = false;
    if (!ping_probe_busy_.compare_exchange_strong(expected, true)) return;

    std::string ip = node->ip;
    uint16_t port = node->port;
    std::string nid = node->id;
    int64_t egress_rtt = node->rtt;

    runInBackground([this, ip, port, nid, egress_rtt]() {
        int rtt_ms = measure_tcp_rtt_ms(ip, port, 1200);
        ping_probe_busy_.store(false);
        if (shutting_down_.load()) return;

        QMetaObject::invokeMethod(this, [this, nid, rtt_ms, egress_rtt]() {
            const auto* cur = currentSelectedNode();
            if (!cur || cur->id != nid) return;
            if (rtt_ms < 0) {
                ping_detail_lbl_->setText("Нода не ответила на TCP-замер (таймаут)");
                return;
            }
            measured_node_rtt_[nid] = rtt_ms;
            double totalEst = (egress_rtt >= 0) ? static_cast<double>(rtt_ms + egress_rtt) : static_cast<double>(rtt_ms);
            ping_graph_->addSample(totalEst);

            ping_big_lbl_->setText(QString("~%1 ms").arg(static_cast<int>(std::round(totalEst))));
            QString detail = QString("До ноды: %1 ms").arg(rtt_ms);
            if (egress_rtt >= 0) detail += QString("  •  Нода→Игра: %1 ms").arg(egress_rtt);
            detail += QString("  •  Jitter: %1 ms").arg(QString::number(ping_graph_->jitter(), 'f', 1));
            ping_detail_lbl_->setText(detail);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::setBoostUiState(const QString& statusText, bool active, bool busy) {
    boost_active_ = active;
    boost_starting_ = busy;

    hero_status_pill_->setText(statusText);
    if (active) {
        hero_status_pill_->setObjectName("statusPillOn");
        boost_btn_->setVisualState(BoostActionButton::VisualState::Active);
        boost_btn_->setText("ОСТАНОВИТЬ");
        boost_btn_->setEnabled(true);
    } else if (busy) {
        hero_status_pill_->setObjectName("statusPillBusy");
        boost_btn_->setVisualState(BoostActionButton::VisualState::Connecting);
        boost_btn_->setText("ПОДКЛЮЧЕНИЕ...");
        boost_btn_->setEnabled(true);
    } else {
        hero_status_pill_->setObjectName("statusPillOff");
        boost_btn_->setVisualState(BoostActionButton::VisualState::Idle);
        boost_btn_->setText("УСКОРИТЬ");
        boost_btn_->setEnabled(!filtered_node_indices_.empty());
    }
    hero_status_pill_->style()->unpolish(hero_status_pill_);
    hero_status_pill_->style()->polish(hero_status_pill_);
    ping_graph_->setBoostActive(active);

    bool lockControls = active || busy;
    mode_combo_->setEnabled(!lockControls);
    zone_combo_->setEnabled(!lockControls);
    node_combo_->setEnabled(!lockControls);
    node_filter_edit_->setEnabled(!lockControls);
    refresh_nodes_btn_->setEnabled(!lockControls);

    for (auto* card : my_game_cards_) {
        bool isSel = (card->gid().toStdString() == selected_gid_);
        card->setActiveFlags(isSel, isSel && (active || busy));
    }
    updateTrayState();
}

void MainWindow::updateTrayState() {
    if (!tray_icon_) return;
    if (tray_stop_action_) tray_stop_action_->setEnabled(boost_active_ || boost_starting_);
    if (boost_active_) {
        tray_icon_->setToolTip(QString("GearUP Linux — %1 • Ускорение активно")
                                   .arg(QString::fromStdString(selected_game_name_)));
    } else if (boost_starting_) {
        tray_icon_->setToolTip("GearUP Linux — Подключение...");
    } else {
        tray_icon_->setToolTip("GearUP Linux — Отключено");
    }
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
    const RelayNode* chosen = currentSelectedNode();
    if (!chosen) {
        QMessageBox::warning(this, "GearUP Linux", "Нет выбранной ноды ускорения.");
        return;
    }

    QString mode = currentRoutingModeKey();
    QString routesPath;
    if (mode == "routes") {
        if (current_vpn_cidrs_.empty()) {
            QMessageBox::warning(
                this, "GearUP Linux",
                "Для этой игры сервер не вернул таблицу маршрутов (route_table).\n"
                "Переключите режим ускорения на «Весь трафик системы» или «Только gearup.slice».");
            return;
        }
        routesPath = activeRoutesPath();
        std::string rerr;
        if (!write_routes_file(routesPath.toStdString(), current_vpn_cidrs_, current_bypass_cidrs_, &rerr)) {
            QMessageBox::critical(this, "GearUP Linux",
                                  "Не удалось записать файл маршрутов: " + QString::fromStdString(rerr));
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
            QString("Не найдены вспомогательные файлы:\ngearup-linux: %1\nelevated: %2\ntproxy: %3")
                .arg(gearup_bin, elev_script, tproxy_script));
        return;
    }
    if (pkexec_bin.isEmpty()) {
        QMessageBox::critical(this, "GearUP Linux", "Не найден pkexec (polkit). Установите polkit.");
        return;
    }

    prev_tcp_tx_ = 0;
    prev_tcp_rx_ = 0;
    prev_stats_ms_ = 0;

    boost_proc_ = std::make_unique<QProcess>(this);
    connect(boost_proc_.get(), &QProcess::readyReadStandardOutput, this, &MainWindow::onBoostStdout);
    connect(boost_proc_.get(), &QProcess::readyReadStandardError, this, &MainWindow::onBoostStderr);
    connect(boost_proc_.get(), QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &MainWindow::onBoostFinished);

    QStringList args = {
        elev_script,
        "--mode", mode,
        "--uid", QString::number(static_cast<unsigned long>(::getuid())),
        "--session-file", QString::fromStdString(SavedSession::default_path()),
        "--bin", gearup_bin,
        "--tproxy", tproxy_script,
        "--gid", QString::fromStdString(selected_gid_),
        "--sid", QString::fromStdString(selected_sid_),
        "--node-ip", QString::fromStdString(chosen->ip),
        "--node-port", QString::number(chosen->port),
        "--node-udp-port", QString::number(chosen->udp_port ? chosen->udp_port : chosen->port),
        "--tcp-port", "19800",
        "--udp-port", "19801",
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

    setBoostUiState("Запрос прав (pkexec)...", false, true);
    appendLog(QString("[boost] Запуск режима '%1' -> %2 (%3:%4)...")
                  .arg(mode, QString::fromStdString(chosen->name), QString::fromStdString(chosen->ip))
                  .arg(chosen->port));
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
            QString modeTag = (currentRoutingModeKey() == "routes")
                                  ? "Авто-маршруты"
                                  : (currentRoutingModeKey() == "global" ? "Весь трафик" : "gearup.slice");
            setBoostUiState(QString("Ускорение активно • %1 • %2").arg(modeTag, line.mid(14)), true, false);
        }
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

            metric_tcp_val_->setText(QString("%1 актив / %2").arg(m.captured(1), m.captured(2)));
            metric_udp_val_->setText(QString("%1 потоков (%2↑ / %3↓)").arg(m.captured(5), m.captured(6), m.captured(7)));
            metric_tx_val_->setText(QString("%1  (%2)").arg(formatBytes(txB), formatRate(txRate)));
            metric_rx_val_->setText(QString("%1  (%2)").arg(formatBytes(rxB), formatRate(rxRate)));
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
    setBoostUiState("Отключено", false, false);
    metric_tcp_val_->setText("0 актив / 0");
    metric_udp_val_->setText("0 сессий");
    metric_tx_val_->setText("0 B");
    metric_rx_val_->setText("0 B");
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

void MainWindow::onArtReady(const QString& url, const QPixmap& pix) {
    if (pix.isNull()) return;
    // Update hero banner if matching selected game
    if (const auto* g = findGameByGid(selected_gid_)) {
        if (pick_game_art_url(*g) == url) {
            hero_cover_lbl_->setPixmap(ArtCache::roundedPixmap(pix, QSize(86, 86), 10));
        }
    }
    // Update My Games cards
    for (auto* card : my_game_cards_) {
        if (card->artUrl() == url) {
            card->setCoverPixmap(pix);
        }
    }
    // Update visible Catalog items
    QIcon roundedIcon;
    for (int i = 0; i < catalog_list_->count(); ++i) {
        auto* item = catalog_list_->item(i);
        if (item->data(Qt::UserRole + 1).toString() == url) {
            if (roundedIcon.isNull()) {
                roundedIcon = QIcon(ArtCache::roundedPixmap(pix, QSize(28, 28), 6));
            }
            item->setIcon(roundedIcon);
        }
    }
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
