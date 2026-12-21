#include "main_window.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QFile>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScreen>
#include <QShortcut>
#include <QStackedWidget>
#include <QWindow>

namespace gearup::gui {

namespace {
QLabel* label(const QString& text, const char* style = "muted") {
    auto* l = new QLabel(text);
    l->setTextFormat(Qt::PlainText);
    l->setObjectName(style);
    return l;
}

QPushButton* button(const QString& text, const char* style = "") {
    auto* b = new QPushButton(text);
    b->setObjectName(style);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

QPushButton* iconButton(Glyph icon, const QString& tip, const char* style = "tool", int size = 32) {
    auto* b = button("", style);
    b->setFocusPolicy(Qt::ClickFocus);
    b->setToolTip(tip);
    b->setAccessibleName(tip);
    b->setFixedSize(size, size);
    b->setIcon(symbol(icon, QColor("#92b4df")));
    b->setIconSize({18, 18});
    return b;
}

QVBoxLayout* sheet(QDialog* dialog, const QString& title) {
    dialog->setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    dialog->setWindowTitle(title);
    dialog->setObjectName("sheet");
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(32, 12, 32, 30);
    layout->setSpacing(14);
    auto* row = new QHBoxLayout;
    row->addWidget(label(title));
    auto* close = iconButton(Glyph::Close, "Закрыть", "close");
    QObject::connect(close, &QPushButton::clicked, dialog, &QDialog::reject);
    row->addWidget(close);
    layout->addLayout(row);
    return layout;
}

QWidget* panel(QVBoxLayout* column, int stretch = 0) {
    auto* frame = new QFrame;
    frame->setObjectName("panel");
    column->addWidget(frame, stretch);
    return frame;
}

void showGuide() {
    QDesktopServices::openUrl(QUrl("https://www.gearupbooster.com/support/how-to-use-gearup.html"));
}

QComboBox* combo() {
    auto* box = new QComboBox;
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    box->setMinimumContentsLength(8);
    box->setMaxVisibleItems(12);
    return box;
}
}  // namespace

void MainWindow::setupUi() {
    setWindowFlag(Qt::FramelessWindowHint);
    auto pal = palette();
    pal.setColor(QPalette::Window, QColor("#0a1125"));
    pal.setColor(QPalette::Base, QColor("#0d1d3b"));
    pal.setColor(QPalette::Text, Qt::white);
    pal.setColor(QPalette::WindowText, Qt::white);
    pal.setColor(QPalette::ButtonText, Qt::white);
    pal.setColor(QPalette::PlaceholderText, QColor("#8194b6"));
    pal.setColor(QPalette::Highlight, QColor("#177bea"));
    setPalette(pal);
    QFile theme(":/assets/theme.qss");
    if (theme.open(QIODevice::ReadOnly)) setStyleSheet(QString::fromUtf8(theme.readAll()));

    auto* shell = new QWidget;
    setCentralWidget(shell);
    auto* root = new QVBoxLayout(shell);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    auto* header = new QWidget;
    header->setFixedHeight(94);
    root->addWidget(header);
    auto* windowTools = new QHBoxLayout;
    windowTools->setContentsMargins(0, 0, 5, 0);
    windowTools->addStretch();
    windowTools->setSpacing(0);
    auto* menuBtn = iconButton(Glyph::Menu, "Меню", "control", 28);
    auto* minimize = iconButton(Glyph::Minimize, "Свернуть", "control", 28);
    auto* closeBtn = iconButton(Glyph::Close, "Закрыть", "close", 28);
    for (auto* b : {menuBtn, minimize, closeBtn}) windowTools->addWidget(b);
    connect(minimize, &QPushButton::clicked, this, &QWidget::showMinimized);
    connect(closeBtn, &QPushButton::clicked, this, &QWidget::close);
    connect(menuBtn, &QPushButton::clicked, this, [this, menuBtn] {
        pending_auto_boost_ = false;
        QMenu menu(this);
        menu.addAction("Мои игры", this, [this] { openCatalog("favorites"); });
        addPreferences(menu.addMenu("Настройки"));
        menu.addAction("Журнал и диагностика", this, [this] { onNavTabChanged(3); });
        menu.addAction("Руководство GearUP", &showGuide);
        menu.addSeparator();
        menu.addAction("Развернуть / восстановить", this,
                       [this] { isMaximized() ? showNormal() : showMaximized(); });
        menu.addAction("Выход", this, &MainWindow::onQuitFromTray);
        menu.exec(menuBtn->mapToGlobal(QPoint(menuBtn->width() - menu.sizeHint().width(), 28)));
    });
    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(29, 0, 39, 0);
    bar->setSpacing(0);
    auto* brand = button("", "plain");
    brand->setFocusPolicy(Qt::ClickFocus);
    brand->setFixedSize(44, 44);
    brand->setIcon(QIcon(":/assets/gearup-linux.svg"));
    brand->setIconSize({44, 44});
    brand->setToolTip("GearUP Linux");
    bar->addWidget(brand);
    bar->addSpacing(26);
    back_btn_ = iconButton(Glyph::Back, "Назад", "back", 26);
    back_btn_->setEnabled(false);
    bar->addWidget(back_btn_);
    bar->addSpacing(27);
    nav_home_ = button("Главная", "nav");
    nav_catalog_ = button("Игры", "nav");
    nav_boost_ = button("Ускорение", "nav");
    nav_boost_->hide();
    for (auto* b : {nav_home_, nav_catalog_, nav_boost_}) {
        b->setCheckable(true);
        b->setFixedSize(100, 40);
        auto* marker = new QLabel(b);
        marker->setGeometry(42, 35, 16, 3);
        marker->setStyleSheet("background: #00cfff; border-radius: 1px;");
        marker->hide();
        connect(b, &QPushButton::toggled, marker, &QLabel::setVisible);
        bar->addWidget(b);
    }
    connect(brand, &QPushButton::clicked, this, [this] { onNavTabChanged(0); });
    connect(back_btn_, &QPushButton::clicked, this, [this] { onNavTabChanged(0); });
    connect(nav_home_, &QPushButton::clicked, this, [this] { onNavTabChanged(0); });
    connect(nav_catalog_, &QPushButton::clicked, this, [this] { openCatalog(""); });
    connect(nav_boost_, &QPushButton::clicked, this, [this] { onNavTabChanged(2); });
    bar->addStretch();
    catalog_search_edit_ = new QLineEdit;
    catalog_search_edit_->setObjectName("search");
    catalog_search_edit_->setPlaceholderText("Найти игру");
    catalog_search_edit_->setFixedSize(208, 36);
    catalog_search_edit_->addAction(symbol(Glyph::Search, QColor("#00a8ff")), QLineEdit::LeadingPosition);
    catalog_search_edit_->setClearButtonEnabled(true);
    bar->addWidget(catalog_search_edit_);
    bar->addSpacing(15);
    account_btn_ = iconButton(Glyph::Account, "Войти", "plain", 46);
    account_btn_->setIcon(symbol(Glyph::Account));
    account_btn_->setIconSize({36, 36});
    vip_badge_ = new QLabel(account_btn_);
    vip_badge_->setPixmap(symbol(Glyph::Vip).pixmap(21, 21));
    vip_badge_->setGeometry(25, 23, 21, 21);
    bar->addWidget(account_btn_);
    connect(account_btn_, &QPushButton::clicked, this, &MainWindow::showAccount);
    auto* top = new QVBoxLayout(header);
    top->setContentsMargins(0, 0, 0, 21);
    top->setSpacing(0);
    top->addLayout(windowTools);
    top->addLayout(bar);

    content_pages_ = new QStackedWidget;
    root->addWidget(content_pages_, 1);
    setupHome();
    setupCatalog();
    setupBoost();
    setupLogs();
    setupLogin();
    suggestions_ = new QListWidget(shell);
    suggestions_->hide();
    suggestions_->setFocusPolicy(Qt::NoFocus);
    suggestions_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    suggestions_->setTextElideMode(Qt::ElideRight);
    connect(suggestions_, &QListWidget::itemClicked, this,
            [this](QListWidgetItem* item) { pickSuggestion(suggestions_->row(item)); });
    connect(catalog_search_edit_, &QLineEdit::textChanged, this, [this] {
        onCatalogFilterChanged();
        updateSuggestions();
    });
    connect(catalog_search_edit_, &QLineEdit::returnPressed, this, [this] {
        if (suggestions_->isVisible())
            pickSuggestion(std::max(0, suggestions_->currentRow()));
        else if (!matches_.empty() && !catalog_search_edit_->text().trimmed().isEmpty())
            onSelectGameByGid(QString::fromStdString(all_games_[matches_.front()].gid));
        else
            onNavTabChanged(1);
    });
    auto* find = new QShortcut(QKeySequence::Find, this);
    connect(find, &QShortcut::activated, this, [this] {
        catalog_search_edit_->setFocus();
        catalog_search_edit_->selectAll();
    });
    setFocusPolicy(Qt::StrongFocus);
    setFocus();
    qApp->installEventFilter(this);
    onNavTabChanged(0);
}

void MainWindow::paintEvent(QPaintEvent* event) {
    QMainWindow::paintEvent(event);
    QPainter p(this);
    p.fillRect(rect(), QColor("#0a1125"));
    if (content_pages_->currentIndex() != 2) return;
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    drawCover(p, rect(), backdrop_);
    QLinearGradient tint(0, 0, 0, height());
    tint.setColorAt(0, QColor(7, 12, 34, 167));
    tint.setColorAt(.5, QColor(10, 13, 39, 98));
    tint.setColorAt(1, QColor(7, 12, 34, 165));
    p.fillRect(rect(), tint);
}

void MainWindow::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton && e->position().y() < 94 && windowHandle())
        windowHandle()->startSystemMove();
    else
        QMainWindow::mousePressEvent(e);
}

void MainWindow::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton && e->position().y() < 94)
        isMaximized() ? showNormal() : showMaximized();
    else
        QMainWindow::mouseDoubleClickEvent(e);
}

void MainWindow::wheelEvent(QWheelEvent* e) {
    if (content_pages_->currentIndex() == 1 && e->angleDelta().y()) {
        changeCatalogPage(e->angleDelta().y() < 0 ? 1 : -1);
        e->accept();
    } else
        QMainWindow::wheelEvent(e);
}

bool MainWindow::eventFilter(QObject* obj, QEvent* e) {
    if (e->type() == QEvent::MouseButtonPress) {
        auto* w = qobject_cast<QWidget*>(obj);
        if (!w || w->window() != this) return false;
        auto* mouse = static_cast<QMouseEvent*>(e);
        QPoint pos = mapFromGlobal(mouse->globalPosition().toPoint());
        if (suggestions_->isVisible() && !suggestions_->geometry().contains(pos) && obj != catalog_search_edit_)
            suggestions_->hide();
        if (!isMaximized() && mouse->button() == Qt::LeftButton && windowHandle()) {
            Qt::Edges edges;
            if (pos.x() < 5) edges |= Qt::LeftEdge;
            if (pos.x() >= width() - 5) edges |= Qt::RightEdge;
            if (pos.y() < 5) edges |= Qt::TopEdge;
            if (pos.y() >= height() - 5) edges |= Qt::BottomEdge;
            if (edges && windowHandle()->startSystemResize(edges)) return true;
        }
    }
    if (obj == catalog_search_edit_ && e->type() == QEvent::KeyPress) {
        int key = static_cast<QKeyEvent*>(e)->key();
        if (key == Qt::Key_Escape) {
            if (suggestions_->isVisible())
                suggestions_->hide();
            else
                catalog_search_edit_->clear();
            return true;
        }
        if (suggestions_->isVisible() && (key == Qt::Key_Down || key == Qt::Key_Up)) {
            suggestions_->setCurrentRow(std::clamp(suggestions_->currentRow() + (key == Qt::Key_Up ? -1 : 1), 0,
                                                   suggestions_->count() - 1));
            return true;
        }
    }
    if (obj == catalog_search_edit_ && e->type() == QEvent::FocusOut) suggestions_->hide();
    if (obj == this && e->type() == QEvent::Resize && suggestions_) suggestions_->hide();
    return QMainWindow::eventFilter(obj, e);
}

void MainWindow::setupHome() {
    auto* page = new QWidget;
    content_pages_->addWidget(page);
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(40, 0, 40, 50);
    column->setSpacing(0);
    home_row_ = new QHBoxLayout;
    home_row_->setSpacing(16);
    column->addLayout(home_row_, 376);
    column->addSpacing(32);
    auto* row = new QHBoxLayout;
    row->setSpacing(18);
    auto* guide = new BannerButton(false);
    guide->setAccessibleName("Как ускорить игру");
    connect(guide, &QPushButton::clicked, &showGuide);
    row->addWidget(guide, 450);
    membership_btn_ = new BannerButton(true);
    connect(membership_btn_, &QPushButton::clicked, this, &MainWindow::showAccount);
    row->addWidget(membership_btn_, 218);
    auto* shortcuts = new QVBoxLayout;
    shortcuts->setSpacing(16);
    my_games_btn_ = button("Мои игры", "tile");
    auto* diagnostics = button("   Диагностика", "tile");
    for (auto* b : {my_games_btn_, diagnostics}) {
        b->setIcon(symbol(b == my_games_btn_ ? Glyph::Gamepad : Glyph::Monitor));
        b->setIconSize({30, 30});
        b->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
        shortcuts->addWidget(b);
    }
    connect(my_games_btn_, &QPushButton::clicked, this, [this] { openCatalog("favorites"); });
    connect(diagnostics, &QPushButton::clicked, this, [this] { onNavTabChanged(3); });
    row->addLayout(shortcuts, 218);
    column->addLayout(row, 136);
}

void MainWindow::setupCatalog() {
    auto* page = new QWidget;
    content_pages_->addWidget(page);
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(40, 0, 40, 22);
    column->setSpacing(12);
    auto* row = new QHBoxLayout;
    catalog_type_combo_ = combo();
    catalog_type_combo_->setMinimumWidth(165);
    catalog_type_combo_->addItem("Все игры", "");
    catalog_type_combo_->addItem("Мои игры", "favorites");
    catalog_type_combo_->addItem("В Steam", "steam");
    catalog_type_combo_->addItem("ПК", "client");
    catalog_type_combo_->addItem("Консоли", "console");
    connect(catalog_type_combo_, &QComboBox::currentIndexChanged, this, &MainWindow::onCatalogFilterChanged);
    catalog_count_lbl_ = label("");
    catalog_status_ = label("", "notice");
    catalog_status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    catalog_status_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    catalog_refresh_btn_ = iconButton(Glyph::Refresh, "Обновить каталог");
    connect(catalog_refresh_btn_, &QPushButton::clicked, this, &MainWindow::onRefreshGames);
    row->addWidget(catalog_type_combo_);
    row->addSpacing(8);
    row->addWidget(catalog_count_lbl_);
    row->addWidget(catalog_status_, 1);
    row->addWidget(catalog_refresh_btn_);
    column->addLayout(row);
    catalog_grid_ = new QGridLayout;
    catalog_grid_->setHorizontalSpacing(16);
    catalog_grid_->setVerticalSpacing(12);
    for (int i = 0; i < 6; ++i) catalog_grid_->setColumnStretch(i, 1);
    for (int i = 0; i < 2; ++i) catalog_grid_->setRowStretch(i, 1);
    column->addLayout(catalog_grid_, 1);
    catalog_empty_ = label("", "heading");
    catalog_empty_->setAlignment(Qt::AlignCenter);
    catalog_grid_->addWidget(catalog_empty_, 0, 0, 2, 6);
    auto* pages = new QHBoxLayout;
    previous_page_ = iconButton(Glyph::Back, "Предыдущая страница", "back");
    next_page_ = iconButton(Glyph::Next, "Следующая страница", "back");
    catalog_page_lbl_ = label("");
    pages->addStretch();
    pages->addWidget(previous_page_);
    pages->addSpacing(10);
    pages->addWidget(catalog_page_lbl_);
    pages->addSpacing(10);
    pages->addWidget(next_page_);
    pages->addStretch();
    column->addLayout(pages);
    connect(previous_page_, &QPushButton::clicked, this, [this] { changeCatalogPage(-1); });
    connect(next_page_, &QPushButton::clicked, this, [this] { changeCatalogPage(1); });
}

void MainWindow::setupLogin() {
    login_ = new QDialog(this);
    auto* box = sheet(login_, "GearUP Linux");
    login_->setFixedWidth(496);
    auto* icon = label("");
    icon->setPixmap(QIcon(":/assets/gearup-linux.svg").pixmap(50, 50));
    box->addWidget(icon, 0, Qt::AlignHCenter);
    box->addWidget(label("Вход в GearUP", "title"), 0, Qt::AlignHCenter);
    box->addWidget(label("Выберите сервис для входа через браузер"), 0, Qt::AlignHCenter);
    auto* providers = new QGridLayout;
    const QStringList names{"Google", "Steam", "Discord", "VK"};
    for (int i = 0; i < names.size(); ++i) {
        auto* b = button(names[i], "provider");
        providers->addWidget(b, i / 2, i % 2);
        connect(b, &QPushButton::clicked, this, [this, key = names[i].toLower()] { onOAuthProvider(key); });
    }
    box->addLayout(providers);
    auto* divider = label("", "divider");
    divider->setFixedHeight(1);
    box->addWidget(divider);
    box->addWidget(label("Или войдите по коду из письма"), 0, Qt::AlignHCenter);
    auto* email = new QHBoxLayout;
    email_edit_ = new QLineEdit;
    email_edit_->setPlaceholderText("Электронная почта");
    email_send_btn_ = button("Получить код");
    email->addWidget(email_edit_, 1);
    email->addWidget(email_send_btn_);
    box->addLayout(email);
    email_code_edit_ = new QLineEdit;
    email_code_edit_->setPlaceholderText("Код подтверждения");
    box->addWidget(email_code_edit_);
    email_login_btn_ = button("Войти", "primary");
    box->addWidget(email_login_btn_);
    connect(email_send_btn_, &QPushButton::clicked, this, &MainWindow::onSendEmailCode);
    connect(email_login_btn_, &QPushButton::clicked, this, &MainWindow::onVerifyEmailCode);
    connect(email_edit_, &QLineEdit::returnPressed, email_send_btn_, &QPushButton::click);
    connect(email_code_edit_, &QLineEdit::returnPressed, email_login_btn_, &QPushButton::click);
    auto* status = new QHBoxLayout;
    oauth_status_label_ = label("", "notice");
    oauth_status_label_->setWordWrap(true);
    status->addWidget(oauth_status_label_, 1);
    oauth_cancel_btn_ = button("Отмена");
    oauth_cancel_btn_->hide();
    status->addWidget(oauth_cancel_btn_);
    box->addLayout(status);
    oauth_url_edit_ = new QLineEdit;
    oauth_url_edit_->setReadOnly(true);
    oauth_url_edit_->hide();
    box->addWidget(oauth_url_edit_);
    connect(oauth_cancel_btn_, &QPushButton::clicked, this, &MainWindow::onCancelOAuth);
    for (auto* b : login_->findChildren<QPushButton*>()) b->setAutoDefault(false);
    connect(login_, &QDialog::rejected, this, [this] {
        onCancelOAuth();
        pending_login_gid_.clear();
    });
}

void MainWindow::showAccount() {
    pending_auto_boost_ = false;
    if (!loggedIn()) {
        onShowLoginPage();
        return;
    }
    QMenu menu(this);
    menu.addAction(account_btn_->toolTip())->setEnabled(false);
    menu.addAction("Сайт GearUP", [] { QDesktopServices::openUrl(QUrl("https://www.gearupbooster.com/")); });
    menu.addSeparator();
    menu.addAction("Сменить аккаунт", this, &MainWindow::onShowLoginPage)
        ->setEnabled(!boost_active_ && !boost_starting_);
    menu.addAction("Выйти из аккаунта", this, &MainWindow::onLogout)
        ->setEnabled(!boost_active_ && !boost_starting_);
    menu.exec(account_btn_->mapToGlobal(QPoint(40 - menu.sizeHint().width(), 48)));
}

void MainWindow::refreshAccountHeader() {
    const bool vip = loggedIn() && session_.vip > 0;
    vip_badge_->setVisible(vip);
    QString name =
        loggedIn() ? QString::fromStdString(session_.nickname.empty() ? session_.phone_uid : session_.nickname)
                   : "Войти в GearUP";
    QString status = vip ? "VIP активен" : "Подписка VIP";
    if (vip && session_.expire_time > 0) {
        const auto date = session_.expire_time > 100000000000LL
                              ? QDateTime::fromMSecsSinceEpoch(session_.expire_time)
                              : QDateTime::fromSecsSinceEpoch(session_.expire_time);
        status = "VIP до " + date.toString("dd.MM.yyyy");
    }
    account_btn_->setToolTip(name + (loggedIn() ? (vip ? "  ·  " + status : "  ·  Без VIP") : ""));
    account_btn_->setAccessibleName(name);
    membership_btn_->setText(vip ? "Подписка\n" + status : "Аккаунт\nGearUP");
    membership_btn_->setToolTip(account_btn_->toolTip());
}

void MainWindow::showRegions(int current) {
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* box = sheet(dialog, QString::fromStdString(selected_game_name_));
    dialog->setFixedSize(680, 480);
    box->addWidget(label("Выберите регион сервера", "title"), 0, Qt::AlignHCenter);
    auto* list = new QListWidget;
    list->setObjectName("regions");
    for (int i = 0; i < zone_combo_->count(); ++i) list->addItem(zone_combo_->itemText(i));
    list->setCurrentRow(current);
    box->addWidget(list, 1);
    auto* manual = button("Выбрать узел вручную", "link");
    box->addWidget(manual, 0, Qt::AlignRight);
    auto choose = [this, list, dialog](bool quick) {
        if (list->currentRow() < 0) return;
        pending_auto_boost_ = quick;
        const int choice = list->currentRow();
        dialog->accept();
        onNavTabChanged(2);
        if (zone_combo_->currentIndex() == choice)
            onZoneChanged(choice);
        else
            zone_combo_->setCurrentIndex(choice);
    };
    connect(list, &QListWidget::itemClicked, dialog, [choose] { choose(true); });
    connect(list, &QListWidget::itemActivated, dialog, [choose, dialog] {
        if (dialog->isVisible()) choose(true);
    });
    connect(manual, &QPushButton::clicked, dialog, [choose] { choose(false); });
    connect(dialog, &QDialog::rejected, this, [this] {
        pending_auto_boost_ = false;
        nav_boost_->hide();
        onNavTabChanged(0);
    });
    list->setFocus();
    dialog->open();
}

void MainWindow::setupBoost() {
    auto* page = new QWidget;
    content_pages_->addWidget(page);
    auto* layout = new QHBoxLayout(page);
    layout->setContentsMargins(34, 10, 34, 34);
    layout->setSpacing(36);
    auto* left = new QVBoxLayout;
    left->setSpacing(9);
    left->setContentsMargins(0, 12, 0, 0);
    left->setAlignment(Qt::AlignTop);
    layout->addLayout(left, 25);
    hero_cover_lbl_ = label("");
    hero_cover_lbl_->setFixedSize(202, 135);
    hero_cover_lbl_->setAlignment(Qt::AlignCenter);
    hero_game_title_ = label("", "title");
    hero_game_title_->setWordWrap(true);
    hero_game_title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    hero_game_sub_ = label("00:00:00", "playTime");
    hero_game_sub_->setToolTip("Время ускорения игры без ожидания запуска и пауз.");
    hero_status_pill_ = label("", "notice");
    hero_status_pill_->setWordWrap(true);
    for (auto* l : {hero_cover_lbl_, hero_game_title_, hero_game_sub_, hero_status_pill_}) {
        l->setAlignment(Qt::AlignCenter);
        left->addWidget(l, 0, l == hero_cover_lbl_ ? Qt::AlignHCenter : Qt::Alignment{});
    }
    boost_btn_ = button("Ускорить", "primary");
    boost_btn_->setFixedWidth(182);
    boost_btn_->setEnabled(false);
    left->addWidget(boost_btn_, 0, Qt::AlignHCenter);
    connect(boost_btn_, &QPushButton::clicked, this, &MainWindow::onToggleBoost);
    auto* settings = button(" Настройки", "link");
    settings->setIcon(symbol(Glyph::Settings, QColor("#14b6ff")));
    left->addWidget(settings, 0, Qt::AlignHCenter);
    auto* logs = button("Журнал соединения", "plain");
    left->addWidget(logs, 0, Qt::AlignHCenter);
    connect(logs, &QPushButton::clicked, this, [this] { onNavTabChanged(3); });
    left->addStretch();

    auto* right = new QVBoxLayout;
    right->setSpacing(14);
    layout->addLayout(right, 65);
    connected_panel_ = panel(right);
    connected_panel_->hide();
    auto* summary = new QGridLayout(connected_panel_);
    summary->setContentsMargins(18, 13, 18, 13);
    summary->setHorizontalSpacing(12);
    summary->setVerticalSpacing(10);
    connected_region_ = label("", "notice");
    connected_node_ = label("", "notice");
    for (auto* value : {connected_region_, connected_node_}) {
        value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        value->setWordWrap(true);
    }
    summary->addWidget(label("Регион сервера", "heading"), 0, 0);
    summary->addWidget(connected_region_, 0, 1);
    summary->addWidget(label("Игровой узел", "heading"), 1, 0);
    summary->addWidget(connected_node_, 1, 1);
    summary->setColumnStretch(1, 1);
    route_panel_ = panel(right);
    auto* routes = new QGridLayout(route_panel_);
    routes->setContentsMargins(17, 12, 17, 12);
    routes->setHorizontalSpacing(10);
    routes->setVerticalSpacing(7);
    zone_combo_ = combo();
    node_combo_ = combo();
    mode_combo_ = combo();
    mode_combo_->addItem("Авто-маршруты игры", "routes");
    mode_combo_->addItem("Весь трафик системы", "global");
    mode_combo_->addItem("Только gearup.slice", "cgroup");
    node_filter_edit_ = new QLineEdit;
    node_filter_edit_->setClearButtonEnabled(true);
    node_filter_edit_->setPlaceholderText("Город или IP");
    node_filter_edit_->setMinimumWidth(128);
    refresh_nodes_btn_ = iconButton(Glyph::Refresh, "Обновить узлы и маршруты");
    probe_ping_btn_ = button("Проверить пинг", "tool");
    routes->addWidget(label("Регион", "heading"), 0, 0);
    routes->addWidget(zone_combo_, 0, 1, 1, 2);
    routes->addWidget(refresh_nodes_btn_, 0, 3);
    routes->addWidget(label("Узел", "heading"), 1, 0);
    routes->addWidget(node_combo_, 1, 1);
    routes->addWidget(node_filter_edit_, 1, 2, 1, 2);
    routes->addWidget(label("Режим", "heading"), 2, 0);
    routes->addWidget(mode_combo_, 2, 1);
    routes->addWidget(probe_ping_btn_, 2, 2, 1, 2);
    routes->setColumnStretch(1, 4);
    routes->setColumnStretch(2, 1);
    route_summary_lbl_ = label("");
    route_summary_lbl_->setWordWrap(true);
    routes->addWidget(route_summary_lbl_, 3, 0, 1, 4);
    connect(settings, &QPushButton::clicked, this, &MainWindow::showGameSettings);
    connect(mode_combo_, &QComboBox::currentIndexChanged, this, &MainWindow::onRoutingModeChanged);
    connect(node_combo_, &QComboBox::currentIndexChanged, this, &MainWindow::onNodeSelectionChanged);
    connect(node_filter_edit_, &QLineEdit::textChanged, this, &MainWindow::onNodeFilterChanged);
    connect(zone_combo_, &QComboBox::currentIndexChanged, this, &MainWindow::onZoneChanged);
    connect(probe_ping_btn_, &QPushButton::clicked, this, &MainWindow::onProbeNodesPing);
    connect(refresh_nodes_btn_, &QPushButton::clicked, this, [this] {
        if (current_zones_.empty())
            onSelectGameByGid(QString::fromStdString(selected_gid_), false);
        else
            onRefreshNodes();
    });

    activity_panel_ = panel(right);
    auto* activity = new QGridLayout(activity_panel_);
    activity->setContentsMargins(18, 16, 18, 16);
    activity->setHorizontalSpacing(18);
    activity->setVerticalSpacing(4);
    activity->setColumnStretch(1, 1);
    instance_count_lbl_ = label("0", "instances");
    instance_count_lbl_->setAlignment(Qt::AlignCenter);
    instance_count_lbl_->setMinimumSize(72, 66);
    instance_count_lbl_->setAccessibleName("Инстансы с ускорением");
    activity_hint_ = label("");
    activity_hint_->setWordWrap(true);
    activity->addWidget(instance_count_lbl_, 0, 0, 2, 1);
    activity->addWidget(label("Инстансы с ускорением", "heading"), 0, 1, Qt::AlignBottom);
    activity->addWidget(activity_hint_, 1, 1, Qt::AlignTop);
    activity_panel_->setToolTip(
        "Считаются процессы игры, получившие данные через GearUP за последние 10 секунд.\n"
        "Если игра не распознаётся, откройте «Настройки» → «Процесс игры».");

    launcher_panel_ = panel(right);
    auto* launch = new QGridLayout(launcher_panel_);
    launch->setContentsMargins(17, 12, 17, 12);
    launch->setVerticalSpacing(6);
    launch_hint_ = label("");
    launch_hint_->setWordWrap(true);
    custom_game_edit_ = new QLineEdit;
    custom_game_edit_->setPlaceholderText("Путь к игре или лаунчеру");
    browse_game_btn_ = iconButton(Glyph::Folder, "Выбрать файл");
    launch_custom_btn_ = button("Запустить игру", "primary");
    copy_steam_btn_ = button("Параметры Steam", "tool");
    copy_steam_btn_->setToolTip("Скопировать параметры запуска Steam");

    launch->addWidget(launch_hint_, 0, 0, 1, 2);
    launch->addWidget(copy_steam_btn_, 0, 2);
    launch->addWidget(launch_custom_btn_, 1, 2);
    launch->addWidget(custom_game_edit_, 1, 0);
    launch->addWidget(browse_game_btn_, 1, 1);

    launch->setColumnStretch(0, 1);
    connect(custom_game_edit_, &QLineEdit::editingFinished, this, &MainWindow::saveLauncher);
    connect(browse_game_btn_, &QPushButton::clicked, this, &MainWindow::onBrowseCustomGame);
    connect(launch_custom_btn_, &QPushButton::clicked, this, &MainWindow::onLaunchCustomGame);
    connect(copy_steam_btn_, &QPushButton::clicked, this, &MainWindow::onCopySteamOptions);

    auto* ping = new QGridLayout(panel(right, 1));
    ping->setContentsMargins(17, 10, 17, 12);
    ping_big_lbl_ = label("— мс", "latency");
    ping_detail_lbl_ = label("");
    ping_detail_lbl_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ping_detail_lbl_->setWordWrap(true);
    ping_graph_ = new PingGraphWidget;
    ping->addWidget(label("Задержка", "heading"), 0, 0);
    ping->addWidget(ping_big_lbl_, 0, 1);
    ping->addWidget(ping_detail_lbl_, 0, 2);
    ping->setColumnStretch(2, 1);
    ping->addWidget(ping_graph_, 1, 0, 1, 3);

    auto* stats = new QGridLayout(panel(right));
    stats->setContentsMargins(17, 13, 17, 13);
    stats->setHorizontalSpacing(18);
    const auto metric = [stats](int col, const QString& title) {
        auto* value = label("—", "value");
        stats->addWidget(label(title), 0, col);
        stats->addWidget(value, 1, col);
        stats->setColumnStretch(col, 1);
        return value;
    };
    metric_tcp_val_ = metric(0, "TCP • активно");
    metric_udp_val_ = metric(1, "UDP • сессии");
    metric_tx_val_ = metric(2, "TCP • отправка");
    metric_rx_val_ = metric(3, "TCP • приём");
    overlay_btn_ = button(" Статистика поверх окон", "tool");
    overlay_btn_->setCheckable(true);
    overlay_btn_->setIcon(symbol(Glyph::Monitor));
    stats->addWidget(overlay_btn_, 2, 0, 1, 2, Qt::AlignLeft);
    connect(overlay_btn_, &QPushButton::toggled, this, [this](bool enabled) {
        refreshOverlay();
        overlay_->setVisible(enabled && boost_active_);
        overlay_btn_->setText(enabled ? " Скрыть статистику" : " Статистика поверх окон");
    });
    showConnectedLayout(false);
    overlay_ = new QLabel(this, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                                    Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput);
    overlay_->setAttribute(Qt::WA_ShowWithoutActivating);
    overlay_->setAttribute(Qt::WA_QuitOnClose, false);
    overlay_->setTextFormat(Qt::PlainText);
    overlay_->setStyleSheet(
        "background: #0c1731; color: #52dfff; font-size: 14px; font-weight: 600; padding: 7px 12px;");
    connect(&elapsed_timer_, &QTimer::timeout, this, &MainWindow::refreshPlayTime);
}

void MainWindow::showConnectedLayout(bool connected) {
    route_panel_->setVisible(!connected);
    connected_panel_->setVisible(connected);
    launcher_panel_->setVisible(!connected);
    activity_panel_->setVisible(connected);
    overlay_btn_->setVisible(connected);
    if (connected) {
        connected_region_->setText(zone_combo_->currentText());
        connected_node_->setText(node_combo_->currentText());
        connected_node_->setToolTip(node_combo_->toolTip());
    } else {
        overlay_btn_->setChecked(false);
    }
}

void MainWindow::refreshOverlay() {
    const auto status = instance_count_ > 0 ? QString("Ускоряется  ·  Инстансов %1").arg(instance_count_)
                                            : QString("Подключено  ·  Ожидание игры");
    overlay_->setText(QString("GearUP    %1    ·    %2    ·    %3    ·    ↓ %4    ↑ %5")
                          .arg(status, ping_big_lbl_->text(), hero_game_sub_->text(), metric_rx_val_->text(),
                               metric_tx_val_->text()));
    overlay_->adjustSize();
    const auto area = screen()->availableGeometry();
    overlay_->move(area.right() - overlay_->width() - 16, area.top() + 16);
}

void MainWindow::addPreferences(QMenu* menu) {
    auto toggle = [this, menu](const QString& name, bool& value) {
        auto* option = menu->addAction(name);
        option->setCheckable(true);
        option->setChecked(value);
        connect(option, &QAction::toggled, this, [this, &value](bool enabled) {
            value = enabled;
            if (!quick_boost_) pending_auto_boost_ = false;
            saveUiPrefs();
        });
        return option;
    };
    toggle("Быстрое ускорение по нажатию на обложку", quick_boost_);
    toggle("Запоминать регион игры", remember_region_);
    toggle("При закрытии во время игры сворачивать в трей", tray_on_close_)->setEnabled(tray_icon_ != nullptr);
}

void MainWindow::showGameSettings() {
    pending_auto_boost_ = false;
    QMenu menu(this);
    addPreferences(&menu);
    menu.addSeparator();
    menu.addAction("Процесс игры…", this, [this] {
        const QString id = QString::fromStdString(selected_gid_);
        bool ok = false;
        const auto name = QInputDialog::getText(this, "Процесс игры",
                                                "Имя файла игры, например GenshinImpact.exe.\n"
                                                "Оставьте поле пустым для автоматического распознавания.\n"
                                                "Эта настройка влияет только на счётчик и таймер.",
                                                QLineEdit::Normal, game_process_names_.value(id), &ok)
                              .trimmed();
        if (!ok) return;
        if (name.isEmpty())
            game_process_names_.remove(id);
        else
            game_process_names_[id] = name;
        ++activity_request_;
        saveUiPrefs();
    });
    if (boost_active_) menu.addAction("Запустить игру", this, &MainWindow::onLaunchCustomGame);
    menu.addAction("Выбрать файл игры", this, &MainWindow::onBrowseCustomGame);
    menu.addAction("Скопировать параметры Steam", this, &MainWindow::onCopySteamOptions);
    menu.exec(boost_btn_->mapToGlobal(QPoint(0, boost_btn_->height() + 30)));
}

void MainWindow::setupLogs() {
    auto* page = new QWidget;
    content_pages_->addWidget(page);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(40, 0, 40, 35);
    layout->setSpacing(14);
    auto* row = new QHBoxLayout;
    row->addWidget(label("Журнал и диагностика", "title"), 1);
    test_conn_btn_ = button("Проверить связь", "primary");
    auto* copy = button("Копировать");
    auto* clear = button("Очистить");
    row->addWidget(test_conn_btn_);
    row->addWidget(copy);
    row->addWidget(clear);
    layout->addLayout(row);
    net_diag_lbl_ = label("Маршруты игры ещё не загружены.");
    net_diag_lbl_->setWordWrap(true);
    layout->addWidget(net_diag_lbl_);
    log_view_ = new QPlainTextEdit;
    log_view_->setReadOnly(true);
    log_view_->setMaximumBlockCount(1500);
    layout->addWidget(log_view_, 1);
    connect(test_conn_btn_, &QPushButton::clicked, this, &MainWindow::onTestHandshake);
    connect(copy, &QPushButton::clicked, this,
            [this] { QApplication::clipboard()->setText(log_view_->toPlainText()); });
    connect(clear, &QPushButton::clicked, log_view_, &QPlainTextEdit::clear);
}

void MainWindow::onNavTabChanged(int index) {
    suggestions_->hide();
    nav_home_->setChecked(index == 0);
    nav_catalog_->setChecked(index == 1);
    nav_boost_->setChecked(index == 2);
    back_btn_->setEnabled(index != 0);
    content_pages_->setCurrentIndex(index);
    if (index != 2) pending_auto_boost_ = false;
    if (index != 1) {
        catalog_search_edit_->clear();
        catalog_type_combo_->setCurrentIndex(0);
    }
    if (index == 1) repopulateCatalogList();
    update();
}

}  // namespace gearup::gui
