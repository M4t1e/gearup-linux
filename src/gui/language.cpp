#include "main_window.hpp"

#include <QActionGroup>
#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLibraryInfo>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QStackedWidget>

namespace gearup::gui {
namespace {
constexpr int sourceRole = Qt::UserRole + 1;
}

void setUiText(QWidget* widget, const char* source) {
    widget->setProperty("textSource", QByteArray(source));
    widget->setProperty("text", MainWindow::tr(source));
}

void addUiItem(QComboBox* box, const char* source, const QVariant& key) {
    box->addItem(MainWindow::tr(source), key);
    box->setItemData(box->count() - 1, QByteArray(source), sourceRole);
}

void MainWindow::addLanguageMenu(QMenu* menu) {
    auto* languages = menu->addMenu(tr("Language"));
    auto* group = new QActionGroup(languages);
    auto add = [&](const QString& code, const QString& title) {
        auto* action = languages->addAction(title);
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(code == language_);
        action->setData(code);
        connect(action, &QAction::triggered, this, [this, code] {
            setLanguage(code);
            saveUiPrefs();
        });
    };
    add("en", "English");
    add("ru", "Русский");
}

void MainWindow::setLanguage(const QString& code) {
    if (code == language_ || (code != "en" && code != "ru")) return;
    if (code == "ru") {
        if (!translator_.load(":/i18n/gearup_ru.qm")) {
            QMessageBox::warning(this, "GearUP Linux", tr("Could not load the language file."));
            return;
        }
        if (qt_translator_.load("qtbase_ru", QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
            qApp->installTranslator(&qt_translator_);
        qApp->installTranslator(&translator_);
    } else {
        qApp->removeTranslator(&translator_);
        qApp->removeTranslator(&qt_translator_);
    }
    language_ = code;
    if (content_pages_) retranslateUi();
}

void MainWindow::translateInputs() {
    guide_btn_->setAccessibleName(tr("How to boost a game"));
    catalog_search_edit_->setPlaceholderText(tr("Find a game"));
    email_edit_->setPlaceholderText(tr("Email address"));
    email_code_edit_->setPlaceholderText(tr("Verification code"));
    node_filter_edit_->setPlaceholderText(tr("City or IP"));
    custom_game_edit_->setPlaceholderText(tr("Path to the game or launcher"));
    hero_game_sub_->setToolTip(tr("Time spent boosting, excluding idle time."));
    copy_steam_btn_->setToolTip(tr("Copy launch options for Steam"));
}

void MainWindow::retranslateUi() {
    for (auto* widget : findChildren<QWidget*>()) {
        const auto source = widget->property("textSource").toByteArray();
        if (!source.isEmpty()) widget->setProperty("text", tr(source.constData()));
        const auto tip = widget->property("tipSource").toByteArray();
        if (!tip.isEmpty()) {
            widget->setToolTip(tr(tip.constData()));
            widget->setAccessibleName(widget->toolTip());
        }
    }
    translateInputs();
    for (auto* box : {catalog_type_combo_, mode_combo_, zone_combo_, node_combo_}) {
        QSignalBlocker blocker(box);
        for (int i = 0; i < box->count(); ++i) {
            const auto source = box->itemData(i, sourceRole).toByteArray();
            if (!source.isEmpty()) box->setItemText(i, tr(source.constData()));
        }
    }
    // Reformat existing rows without selecting a different relay or starting a new probe.
    for (int i = 0; i < zone_combo_->count() && i < int(current_zones_.size()); ++i)
        zone_combo_->setItemText(i, zoneLabel(current_zones_[i]));
    for (int i = 0; i < node_combo_->count() && i < int(filtered_node_indices_.size()); ++i) {
        const auto& node = current_nodes_[filtered_node_indices_[i]];
        node_combo_->setItemText(i, nodeLabel(node, node_combo_->itemData(i).toInt() < 0));
    }
    if (!node_combo_->placeholderText().isEmpty()) node_combo_->setPlaceholderText(tr("No matches"));
    if (tray_icon_) {
        tray_show_action_->setText(tr("Show GearUP Linux"));
        tray_stop_action_->setText(tr("Stop boosting"));
        tray_quit_action_->setText(tr("Quit"));
        updateTrayState();
    }
    refreshAccountHeader();
    rebuildMyGamesGrid();
    if (content_pages_->currentIndex() == 1) repopulateCatalogList();
    updateSuggestions();
    if (nav_boost_->isHidden())
        net_diag_lbl_->setText(tr("Game routes have not loaded yet."));
    else
        updateRouteSummaryLabel();
    if (!steam_id_.isEmpty() && custom_game_edit_->text().trimmed().isEmpty())
        custom_game_edit_->setPlaceholderText("Steam  ·  " + QString::fromStdString(selected_game_name_));
    refreshPingLabels();
    if (boost_active_) {
        const auto packets = metric_udp_val_->property("packets").toStringList();
        if (packets.size() == 2)
            metric_udp_val_->setToolTip(tr("Packets  ↑ %1   ↓ %2").arg(packets[0], packets[1]));
        showConnectedLayout(true);
        updateActivityStatus();
        refreshOverlay();
    }
    updateGameCards();
    update();
}
}  // namespace gearup::gui
