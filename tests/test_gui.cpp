#include "main_window.hpp"

#include <QComboBox>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>

namespace gearup::gui {

class GuiTest : public QObject {
    Q_OBJECT

    QTemporaryDir config_;

    static void setAccount(MainWindow& w) {
        w.session_.phone_uid = "test";
        w.session_.token = "fixture";
    }

private slots:
    void initTestCase() {
        QVERIFY(config_.isValid());
        qputenv("XDG_CONFIG_HOME", config_.path().toUtf8());
        qputenv("XDG_CACHE_HOME", config_.path().toUtf8());
        QApplication::setStyle("Fusion");
    }

    void homeAndLogin() {
        MainWindow w(true);
        w.show();
        QTRY_VERIFY(w.isActiveWindow());
        QCOMPARE(w.content_pages_->currentIndex(), 0);
        QCOMPARE(w.my_game_cards_.size(), 4u);
        QVERIFY(!w.loggedIn());
        auto* first = w.my_game_cards_.front();
        QCOMPARE(first->size(), QSize(218, 376));
        QTest::mouseMove(first, first->rect().center());
        auto pin = first->findChildren<QPushButton*>();
        QCOMPARE(pin.size(), 2);
        QVERIFY(pin.back()->isVisible());
        QTest::mouseClick(pin.back(), Qt::LeftButton);
        QCOMPARE(w.favorite_gids_.size(), 1u);
        w.my_games_btn_->click();
        QCOMPARE(w.catalog_cards_.size(), 1u);
        w.catalog_cards_.front()->click();
        QVERIFY(w.login_->isVisible());
        QVERIFY(!w.pending_login_gid_.isEmpty());
        w.login_->reject();
        QVERIFY(w.pending_login_gid_.isEmpty());
        QVERIFY(!w.boost_proc_);
        w.back_btn_->click();
        QCOMPARE(w.content_pages_->currentIndex(), 0);
        w.resize(920, 650);
        QApplication::processEvents();
        QCOMPARE(w.size(), QSize(920, 650));
        QVERIFY(w.my_game_cards_.back()->geometry().right() < w.width());
    }

    void searchAndPaging() {
        MainWindow w(true);
        w.show();
        QTRY_VERIFY(w.isActiveWindow());
        for (int i = 0; i < 260; ++i) {
            GameEntry g;
            g.gid = std::to_string(i);
            g.name = "Game " + g.gid;
            g.type = "client";
            if (i == 259) g.search_string = "alias;поиск";
            w.all_games_.push_back(g);
        }
        w.catalog_search_edit_->setFocus();
        w.catalog_search_edit_->setText("Поиск");
        QCOMPARE(w.matches_.size(), 1u);
        QVERIFY(w.suggestions_->isVisible());
        auto* items = w.suggestions_;
        QTest::mouseClick(items->viewport(), Qt::LeftButton, {}, items->visualItemRect(items->item(0)).center());
        QCOMPARE(w.pending_login_gid_, QString("259"));
        w.login_->reject();
        w.openCatalog("");
        QCOMPARE(w.matches_.size(), 264u);
        QCOMPARE(w.catalog_cards_.size(), 12u);
        w.changeCatalogPage(21);
        QCOMPARE(w.catalog_cards_.back()->gid(), QString("259"));
        QVERIFY(!w.next_page_->isEnabled());
        w.catalog_search_edit_->setText("Game 25");
        QCOMPARE(w.catalog_page_, 0);
        QCOMPARE(w.catalog_cards_.front()->gid(), QString("25"));
        w.catalog_search_edit_->setText("missing");
        QVERIFY(w.catalog_empty_->isVisible());
        QVERIFY(w.catalog_cards_.empty());
    }

    void chooseRegionAndCancelQuickBoost() {
        MainWindow w(true);
        w.show();
        setAccount(w);
        const auto id = w.my_game_cards_.front()->gid();
        w.onSelectGameByGid(id);
        w.displayZones({{"1", "Europe", "eu", "", false}, {"2", "America", "us", "", false}});
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        auto* regions = dialog->findChild<QListWidget*>();
        QVERIFY(regions);
        QTest::mouseClick(regions->viewport(), Qt::LeftButton, {},
                          regions->visualItemRect(regions->item(1)).center());
        QCOMPARE(w.selected_sid_, std::string("us"));
        QVERIFY(w.pending_auto_boost_);
        w.nav_home_->click();
        QVERIFY(!w.pending_auto_boost_);
        w.onSelectGameByGid(id);
        w.displayZones({{"1", "Europe", "eu", "", false}, {"2", "America", "us", "", false}});
        QCOMPARE(w.zone_combo_->currentIndex(), 1);
        QVERIFY(!QApplication::activeModalWidget());
        w.mode_combo_->setCurrentIndex(1);
        QVERIFY(!w.pending_auto_boost_);
        QCOMPARE(w.currentRoutingModeKey(), QString("global"));
        w.custom_game_edit_->setText("/example/a folder/game");
        w.saveLauncher();
        w.onSelectGameByGid(w.my_game_cards_[1]->gid(), false);
        QVERIFY(w.custom_game_edit_->text().isEmpty());
        w.onSelectGameByGid(id, false);
        QCOMPARE(w.custom_game_edit_->text(), QString("/example/a folder/game"));
    }

    void autoNodeFilteringAndStats() {
        MainWindow w(true);
        setAccount(w);
        w.onSelectGameByGid(w.my_game_cards_.front()->gid(), false);
        w.displayZones({{"1", "Europe", "eu", "", false}});
        RelayNode a, b, c;
        a.id = "1";
        a.name = "Paris";
        a.rtt = 60;
        b.id = "2";
        b.name = "London";
        b.rtt = 10;
        c.id = "3";
        c.name = "Berlin";
        c.rtt = 5;
        a.ip = "192.0.2.1";
        b.ip = "192.0.2.2";
        c.ip = "192.0.2.3";
        a.port = b.port = c.port = 9876;
        w.current_nodes_ = {a, b, c};
        w.measured_node_rtt_ = {{"192.0.2.1:9876", 10}, {"192.0.2.2:9876", 30}, {"192.0.2.3:9876", -1}};
        w.repopulateNodeCombo();
        QVERIFY(w.currentSelectedNode());
        w.repopulateNodeCombo();
        QVERIFY(w.currentSelectedNode());
        QCOMPARE(w.currentSelectedNode()->id, std::string("2"));
        w.node_combo_->setCurrentIndex(1);
        w.repopulateNodeCombo();
        QVERIFY(w.currentSelectedNode());
        QCOMPARE(w.currentSelectedNode()->id, std::string("1"));
        w.node_filter_edit_->setText("BER");
        QVERIFY(w.currentSelectedNode());
        QCOMPARE(w.currentSelectedNode()->id, std::string("3"));
        w.node_filter_edit_->setText("none");
        QVERIFY(!w.currentSelectedNode());
        QVERIFY(!w.boost_btn_->isEnabled());
        w.node_filter_edit_->clear();
        QVERIFY(w.currentSelectedNode());
        QCOMPARE(w.currentSelectedNode()->id, std::string("2"));
        w.feedBoostOutput("[boost-re");
        QVERIFY(!w.boost_active_);
        w.feedBoostOutput("ady] session_id=example\n[stats] tcp_active=2 tcp_total=3 tcp_tx=10B tcp_rx=");
        QVERIFY(w.boost_active_);
        QVERIFY(!w.log_view_->toPlainText().contains("example"));
        QVERIFY(!w.mode_combo_->isEnabled());
        QVERIFY(w.route_panel_->isHidden());
        QVERIFY(!w.connected_panel_->isHidden());
        QCOMPARE(w.connected_region_->text(), QString("Europe"));
        w.overlay_btn_->click();
        QVERIFY(w.overlay_btn_->isChecked());
        QVERIFY(!w.probe_ping_btn_->isEnabled());
        w.feedBoostOutput("20B udp_sessions=5 udp_tx=6 udp_rx=7\n");
        QCOMPARE(w.metric_tcp_val_->text(), QString("2 / 3"));
        QCOMPARE(w.metric_udp_val_->text(), QString("5"));
        QCOMPARE(w.metric_rx_val_->toolTip(), QString("20 B"));
        w.onBoostFinished(0, QProcess::NormalExit);
        QVERIFY(!w.boost_active_);
        QVERIFY(w.mode_combo_->isEnabled());
        QVERIFY(!w.overlay_btn_->isChecked());
        QVERIFY(w.overlay_->isHidden());
        auto previous = w.active_node_req_.load();
        w.resetNodes();
        QVERIFY(w.active_node_req_ > previous);
        QVERIFY(!w.currentSelectedNode());
        QVERIFY(!w.boost_btn_->isEnabled());
    }

    void processLifecycle() {
        MainWindow w(true);
        setAccount(w);
        w.onSelectGameByGid(w.my_game_cards_.front()->gid(), false);
        w.displayZones({{"1", "Europe", "eu", "", false}});
        // Only exercise the pipe protocol. Never start pkexec or touch host routing.
        const QString script = R"(echo '[boost-ready] session_id=test'
echo '[stats] tcp_active=1 tcp_total=8 tcp_tx=10B tcp_rx=20B udp_sessions=2 udp_tx=7 udp_rx=8'
read -r command
test "$command" = STOP)";
        w.startBoostProcess("/bin/sh", {"-c", script});
        QVERIFY(w.boost_starting_);
        QTRY_VERIFY(w.boost_active_);
        QTRY_COMPARE(w.metric_tcp_val_->text(), QString("1 / 8"));
        w.boost_btn_->click();
        QTRY_VERIFY(!w.boost_active_);
        QCOMPARE(w.boost_proc_->exitCode(), 0);
        QVERIFY(!w.stopping_);
        QVERIFY(!w.elapsed_timer_.isActive());
        w.startBoostProcess(config_.filePath("missing-helper"), {});
        QTRY_VERIFY(!w.boost_starting_);
        QVERIFY(!w.boost_active_);
        QVERIFY(w.zone_combo_->isEnabled());
    }

    void settingsAndMigration() {
        MainWindow w(true);
        QVERIFY(QDir().mkpath(config_.filePath("gearup-linux")));
        QFile settings(config_.filePath("gearup-linux/ui.json"));
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write(
            R"({"last_gid":"game","last_sid":"eu","custom_game":"/game path","routing_mode":"cgroup","favorites":["game","game"]})");
        settings.close();
        w.loadUiPrefs();
        QCOMPARE(w.game_regions_["game"], QString("eu"));
        QCOMPARE(w.launcher_paths_["game"], QString("/game path"));
        QCOMPARE(w.currentRoutingModeKey(), QString("cgroup"));
        QCOMPARE(w.favorite_gids_.size(), 1u);
        QMenu menu;
        w.addPreferences(&menu);
        menu.actions().first()->trigger();
        QVERIFY(!w.quick_boost_);
        setAccount(w);
        w.onSelectGameByGid(w.my_game_cards_.front()->gid());
        QVERIFY(!w.pending_auto_boost_);
        w.smoke_test_ = false;
        w.saveUiPrefs();
        w.smoke_test_ = true;
        MainWindow other(true);
        other.loadUiPrefs();
        QVERIFY(!other.quick_boost_);
        QCOMPARE(other.launcher_paths_["game"], QString("/game path"));
        QCOMPARE(other.game_regions_["game"], QString("eu"));
    }

    void loginResumesSelectedGame() {
        MainWindow w(true);
        auto gid = w.my_game_cards_.at(2)->gid();
        w.onSelectGameByGid(gid);
        QVERIFY(w.login_->isVisible());
        SavedSession fixture;
        fixture.phone_uid = "test";
        fixture.token = "fixture";
        w.loginSucceeded(fixture);
        QCOMPARE(w.selected_gid_, gid.toStdString());
        QVERIFY(w.pending_auto_boost_);
        QVERIFY(!w.login_->isVisible());
        QCOMPARE(w.content_pages_->currentIndex(), 2);
        w.onLogout();
        QVERIFY(!w.loggedIn());
        QVERIFY(!w.pending_auto_boost_);
        QVERIFY(w.nav_boost_->isHidden());
        QCOMPARE(w.content_pages_->currentIndex(), 0);
    }

    void steamManifests() {
        auto root = config_.filePath("Steam");
        auto extra = config_.filePath("More Games");
        QVERIFY(QDir().mkpath(root + "/steamapps"));
        QVERIFY(QDir().mkpath(extra + "/steamapps"));
        QFile vdf(root + "/steamapps/libraryfolders.vdf");
        QVERIFY(vdf.open(QIODevice::WriteOnly));
        vdf.write("\"path\" \"" + extra.toUtf8() + "\"");
        vdf.close();
        QFile acf(extra + "/steamapps/appmanifest_123.acf");
        QVERIFY(acf.open(QIODevice::WriteOnly));
        acf.write("\"name\" \"Game™: One\"");
        acf.close();
        SteamLibrary steam;
        steam.refresh({root});
        QCOMPARE(steam.appId("Game One"), QString("123"));
        QVERIFY(steam.appId("Game").isEmpty());
    }
};

}  // namespace gearup::gui

QTEST_MAIN(gearup::gui::GuiTest)
#include "test_gui.moc"
