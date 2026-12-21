#include "main_window.hpp"

#include <QComboBox>
#include <QDir>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QSaveFile>
#include <QStackedWidget>
#include <QStandardPaths>

namespace gearup::gui {
namespace {
constexpr int kPageSize = 12;

QString cacheFile() {
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/games.json";
}

QJsonArray readArray(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).array();
}

void clearCards(std::vector<GameCardWidget*>& cards, QLayout* layout) {
    for (auto* card : cards) {
        layout->removeWidget(card);
        card->hide();
        card->deleteLater();
    }
    cards.clear();
}

QString imageUrl(const GameEntry& game, bool logo = false) {
    if (logo && !game.logo_url.empty()) return QString::fromStdString(game.logo_url);
    if (!game.card_url.empty()) return QString::fromStdString(game.card_url);
    return QString::fromStdString(game.bg_url.empty() ? game.logo_url : game.bg_url);
}
}  // namespace

void MainWindow::loadCatalog() {
    auto games = smoke_test_ ? QJsonArray{} : readArray(cacheFile());
    catalog_loaded_ = !games.empty();
    if (!catalog_loaded_) games = readArray(":/assets/featured.json");
    all_games_.clear();
    for (const auto& item : games) {
        const auto g = item.toObject();
        auto field = [&](const char* name) { return g[name].toString().toStdString(); };
        if (field("gid").empty()) continue;
        all_games_.push_back({field("gid"), field("name"), field("sub"), field("key"), field("search"),
                              field("sid"), field("type"), field("logo"), field("card"), field("bg")});
    }
    rebuildMyGamesGrid();
    onCatalogFilterChanged();
}

void MainWindow::saveCatalog() const {
    QJsonArray games;
    for (const auto& g : all_games_) {
        QJsonObject item;
        auto add = [&](const char* name, const std::string& value) {
            if (!value.empty()) item[name] = QString::fromStdString(value);
        };
        add("gid", g.gid);
        add("name", g.name);
        add("sub", g.subname);
        add("key", g.search_key);
        add("search", g.search_string);
        add("sid", g.default_sid);
        add("type", g.type);
        add("logo", g.logo_url);
        add("card", g.card_url);
        add("bg", g.bg_url);
        games.append(item);
    }
    QSaveFile f(cacheFile());
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(games).toJson(QJsonDocument::Compact));
        f.commit();
    }
}

void MainWindow::setFavorite(const QString& gid, bool pin) {
    auto id = gid.toStdString();
    std::erase(favorite_gids_, id);
    if (pin) favorite_gids_.insert(favorite_gids_.begin(), id);
    saveUiPrefs();
    rebuildMyGamesGrid();
    if (catalog_type_combo_->currentData() == "favorites")
        onCatalogFilterChanged();
    else if (content_pages_->currentIndex() == 1)
        repopulateCatalogList();
}

GameCardWidget* MainWindow::createCard(const GameEntry& game, bool large) {
    const auto gid = QString::fromStdString(game.gid);
    bool pinned = std::find(favorite_gids_.begin(), favorite_gids_.end(), game.gid) != favorite_gids_.end();
    auto* card = new GameCardWidget(gid, QString::fromStdString(game.name), imageUrl(game), large, pinned);
    card->setBoosting(game.gid == selected_gid_ && (boost_active_ || boost_starting_));
    if (!smoke_test_) card->setCoverPixmap(art_cache_->getOrFetch(card->artUrl()));
    connect(card, &QPushButton::clicked, this, [this, gid] { onSelectGameByGid(gid); });
    connect(card, &GameCardWidget::settingsRequested, this, [this, gid] { onSelectGameByGid(gid, false); });
    connect(card, &GameCardWidget::pinRequested, this, [this, gid, pinned] { setFavorite(gid, !pinned); });
    connect(card, &GameCardWidget::promoteRequested, this, [this, gid] { setFavorite(gid, true); });
    return card;
}

void MainWindow::rebuildMyGamesGrid() {
    clearCards(my_game_cards_, home_row_);
    auto add = [this](const GameEntry* g) {
        if (!g || std::any_of(my_game_cards_.begin(), my_game_cards_.end(),
                              [g](const auto* c) { return c->gid().toStdString() == g->gid; }))
            return;
        auto* card = createCard(*g, true);
        home_row_->addWidget(card, 1);
        my_game_cards_.push_back(card);
    };
    for (const auto& id : favorite_gids_) {
        if (my_game_cards_.size() == 4) break;
        add(findGameByGid(id));
    }
    for (const auto& item : readArray(":/assets/featured.json")) {
        if (my_game_cards_.size() == 4) break;
        add(findGameByGid(item.toObject()["gid"].toString().toStdString()));
    }
    for (const auto& g : all_games_) {
        if (my_game_cards_.size() == 4) break;
        add(&g);
    }
    my_games_btn_->setText(QString("   Мои игры (%1)").arg(favorite_gids_.size()));
}

void MainWindow::openCatalog(const QString& filter) {
    catalog_search_edit_->clear();
    catalog_type_combo_->setCurrentIndex(catalog_type_combo_->findData(filter));
    catalog_page_ = 0;
    onNavTabChanged(1);
}

void MainWindow::onCatalogFilterChanged() {
    const QString q = catalog_search_edit_->text().trimmed();
    const QString filter = catalog_type_combo_->currentData().toString();
    matches_.clear();
    const auto match = [&](const GameEntry& g) {
        if (filter == "steam" && (g.type != "client" || steam_.appId(QString::fromStdString(g.name)).isEmpty()))
            return;
        if (filter == "client" && g.type != "client") return;
        if (filter == "console" && g.type == "client") return;
        if (!q.isEmpty()) {
            const auto contains = [&](const std::string& value) {
                return QString::fromStdString(value).contains(q, Qt::CaseInsensitive);
            };
            if (!contains(g.name) && !contains(g.search_key) && !contains(g.search_string) &&
                !contains(g.subname) && !contains(g.gid))
                return;
        }
        matches_.push_back(static_cast<int>(&g - all_games_.data()));
    };
    if (filter == "favorites") {
        for (const auto& gid : favorite_gids_)
            if (auto* g = findGameByGid(gid)) match(*g);
    } else {
        for (const auto& g : all_games_) match(g);
    }
    if (!q.isEmpty()) {
        auto rank = [&](int i) {
            const auto name = QString::fromStdString(all_games_[i].name);
            if (name.compare(q, Qt::CaseInsensitive) == 0) return 0;
            if (name.startsWith(q, Qt::CaseInsensitive)) return 1;
            return 2;
        };
        std::stable_sort(matches_.begin(), matches_.end(), [&](int a, int b) { return rank(a) < rank(b); });
    }
    catalog_page_ = 0;
    if (content_pages_->currentIndex() == 1) repopulateCatalogList();
}

void MainWindow::changeCatalogPage(int delta) {
    const int next = catalog_page_ + delta;
    if (next >= 0 && next * kPageSize < static_cast<int>(matches_.size())) {
        catalog_page_ = next;
        repopulateCatalogList();
    }
}

void MainWindow::repopulateCatalogList() {
    clearCards(catalog_cards_, catalog_grid_);
    const int count = static_cast<int>(matches_.size());
    const int pages = std::max(1, (count + kPageSize - 1) / kPageSize);
    catalog_page_ = std::clamp(catalog_page_, 0, pages - 1);
    const int offset = catalog_page_ * kPageSize;
    for (int i = 0; i < kPageSize && i + offset < count; ++i) {
        auto* card = createCard(all_games_[matches_[offset + i]], false);
        catalog_cards_.push_back(card);
        catalog_grid_->addWidget(card, i / 6, i % 6);
    }
    catalog_empty_->setVisible(!count);
    if (catalog_type_combo_->currentData() == "steam" && catalog_search_edit_->text().trimmed().isEmpty())
        catalog_empty_->setText("Установленные игры Steam не найдены. Обновите каталог после установки.");
    else
        catalog_empty_->setText(catalog_type_combo_->currentData() == "favorites" && favorite_gids_.empty()
                                    ? "В разделе «Все игры» нажмите + на обложке, чтобы добавить игру."
                                    : "Ничего не найдено. Попробуйте другое название.");
    catalog_count_lbl_->setText(QString("Найдено игр  ·  %1").arg(count));
    catalog_page_lbl_->setText(QString("%1  /  %2").arg(catalog_page_ + 1).arg(pages));
    previous_page_->setEnabled(catalog_page_ > 0);
    next_page_->setEnabled(catalog_page_ + 1 < pages);
}

void MainWindow::updateSuggestions() {
    suggestions_->clear();
    if (catalog_search_edit_->text().trimmed().isEmpty() || content_pages_->currentIndex() == 1 ||
        !catalog_search_edit_->hasFocus()) {
        suggestions_->hide();
        return;
    }
    for (int i = 0; i < std::min<int>(5, matches_.size()); ++i)
        suggestions_->addItem(QString::fromStdString(all_games_[matches_[i]].name));
    suggestions_->addItem(matches_.empty() ? "Ничего не найдено"
                                           : QString("Все результаты (%1)").arg(matches_.size()));
    auto pos = catalog_search_edit_->mapTo(centralWidget(), QPoint(-34, 46));
    suggestions_->setGeometry(QRect(pos, QSize(278, 16 + suggestions_->count() * 38)));
    suggestions_->show();
    suggestions_->raise();
}

void MainWindow::pickSuggestion(int row) {
    suggestions_->hide();
    if (row < 0 || row >= suggestions_->count() - 1 || row >= int(matches_.size()))
        onNavTabChanged(1);
    else
        onSelectGameByGid(QString::fromStdString(all_games_[matches_[row]].gid));
}

void MainWindow::refreshHeroBanner() {
    const auto* g = findGameByGid(selected_gid_);
    if (!g) return;
    hero_game_title_->setText(QString::fromStdString(g->name));
    QPixmap logo;
    backdrop_ = {};
    if (!smoke_test_) {
        logo = art_cache_->getOrFetch(imageUrl(*g, true));
        backdrop_ = art_cache_->getOrFetch(QString::fromStdString(g->bg_url));
    }
    if (logo.isNull()) logo = QIcon(":/assets/gearup-linux.svg").pixmap(100, 100);
    hero_cover_lbl_->setPixmap(
        logo.scaled(hero_cover_lbl_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    update();
}

void MainWindow::onArtReady(const QString& url, const QPixmap& pix) {
    if (const auto* g = findGameByGid(selected_gid_)) {
        if (url == imageUrl(*g, true))
            hero_cover_lbl_->setPixmap(
                pix.scaled(hero_cover_lbl_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
        if (url == QString::fromStdString(g->bg_url)) {
            backdrop_ = pix;
            update();
        }
    }
    for (const auto* cards : {&my_game_cards_, &catalog_cards_}) {
        for (auto* card : *cards)
            if (card->artUrl() == url) card->setCoverPixmap(pix);
    }
}
}  // namespace gearup::gui
