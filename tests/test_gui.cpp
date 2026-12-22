#include "main_window.hpp"

#include <QComboBox>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QPlainTextEdit>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>

#include <arpa/inet.h>
#include <unistd.h>
#include <iostream>
#include <sstream>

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

    void replyWindow() {
        FlowActivity flow;
        const auto now = monotonic_ms();
        std::ostringstream out;
        flow.write(out, now, 'u', 1, 123, 2, 456);
        QVERIFY(out.str().empty());
        flow.delivered(now);
        flow.delivered(now + 4000);
        QCOMPARE(flow.first_ms, now);
        QVERIFY(flow.recent(now + 4000 + FlowActivity::idle_ms - 1));
        QVERIFY(!flow.recent(now + 4000 + FlowActivity::idle_ms));
        flow.delivered(now + 4000 + FlowActivity::idle_ms);
        QCOMPARE(flow.first_ms, flow.last_ms);
    }

    void wineSocketOwnership() {
        QTemporaryDir proc;
        QVERIFY(proc.isValid());
        auto write = [&proc](const QString& name, const QByteArray& bytes) {
            QFile file(proc.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        // Wine keeps a duplicate fd in wineserver. The game name is truncated
        // in comm, but argv[0] has the actual executable in the Wine prefix.
        QVERIFY(QDir().mkpath(proc.filePath("net")));
        for (const auto& pid : {"17", "19"}) {
            auto dir = QString::fromLatin1(pid);
            QVERIFY(QDir().mkpath(proc.filePath(dir + "/fd")));
            QVERIFY(::symlink("socket:[5678]", QFile::encodeName(proc.filePath(dir + "/fd/8"))) == 0);
        }
        QVERIFY(write("17/comm", "GenshinImpact.e\n"));
        QVERIFY(write("17/cmdline", R"(Z:\Games\Genshin Impact\GenshinImpact.exe)"));
        QVERIFY(write("19/comm", "wineserver\n"));
        const auto uid = QByteArray::number(getuid());
        QVERIFY(write("net/udp6",
                      "1: 0000000000000000FFFF00000100007F:8181 "
                      "0000000000000000FFFF0000010000C0:5655 01 0:0 0:0 0 " +
                          uid + " 0 5678\n"));
        const auto now = monotonic_ms();
        std::ostringstream report;
        FlowActivity{now, now}.write(report, now, 'u', 0x0100007F, 0x8181, 0x010000C0, 0x5655);
        const auto flows = QByteArray::fromStdString(report.str());
        const GameIdentity game{"Genshin Impact", "wineserver;HoYoPlay;genshin", {}};
        QCOMPARE(detectGameActivity(game, flows, proc.path()).instances, 1);
        QCOMPARE(detectGameActivity({"Other title", {}, "GenshinImpact.exe"}, flows, proc.path()).instances, 1);
        QCOMPARE(detectGameActivity({"Genshin Impact", {}, "Other.exe"}, flows, proc.path()).instances, 0);
        QVERIFY(write("17/comm", "HoYoPlay.exe\n"));
        QCOMPARE(detectGameActivity(game, flows, proc.path()).instances, 0);
    }

    void switchLanguage() {
        {
            MainWindow w(true);
            const bool russian = QLocale().language() == QLocale::Russian;
            QCOMPARE(w.nav_home_->text(), russian ? QString("Главная") : QString("Home"));
            w.setLanguage("ru");
            setAccount(w);
            w.onSelectGameByGid(w.my_game_cards_.front()->gid(), false);
            w.displayZones({{"1", "Europe", "eu", "", true}});
            RelayNode node;
            node.id = "1";
            node.name = "Frankfurt";
            node.ip = "192.0.2.1";
            node.port = 9876;
            node.rtt = 9;
            w.current_nodes_ = {node};
            w.measured_node_rtt_ = {{"192.0.2.1:9876", 34}};
            w.repopulateNodeCombo();
            w.readBoostLine("[boost-ready] session_id=test");
            w.readBoostLine("[stats] tcp_active=3 tcp_total=5 tcp_tx=100B tcp_rx=200B udp_sessions=2 "
                            "udp_tx=8 udp_rx=10 flows=");
            w.relay_ping_ms_ = 34;
            w.ping_graph_->addSample(43);
            w.refreshPingLabels();
            w.overlay_btn_->click();
            const auto now = monotonic_ms();
            w.updateGameActivity({1, now - 4500, now});
            QCOMPARE(w.nav_home_->text(), QString("Главная"));
            QCOMPARE(w.ping_big_lbl_->text(), QString("~43 мс"));
            const auto elapsed = w.hero_game_sub_->text();
            QVERIFY(elapsed != "00:00:00");
            QMenu menu;
            w.addLanguageMenu(&menu);
            auto* languages = menu.actions().first()->menu();
            QVERIFY(languages);
            QCOMPARE(languages->title(), QString("Язык"));
            QCOMPARE(languages->actions().size(), 2);
            QVERIFY(languages->actions().last()->isChecked());
            languages->actions().first()->trigger();
            QCOMPARE(w.hero_game_sub_->text(), elapsed);
            QCOMPARE(w.metric_tcp_val_->text(), QString("3 / 5"));
            QCOMPARE(w.metric_udp_val_->text(), QString("2"));
            QVERIFY(w.metric_udp_val_->toolTip().startsWith("Packets"));
            w.smoke_test_ = false;
            w.saveUiPrefs();
            w.smoke_test_ = true;
            QCOMPARE(w.language_, QString("en"));
            QCOMPARE(w.nav_home_->text(), QString("Home"));
            QCOMPARE(w.mode_combo_->currentText(), QString("Game servers"));
            QCOMPARE(w.connected_region_->text(), QString("Europe (auto)"));
            QCOMPARE(w.connected_node_->text(), QString("Auto  ·  Frankfurt  ~43 ms"));
            QCOMPARE(w.currentSelectedNode()->id, std::string("1"));
            QCOMPARE(w.hero_status_pill_->text(), QString("Boosting"));
            QCOMPARE(w.ping_big_lbl_->text(), QString("~43 ms"));
            QVERIFY(w.ping_detail_lbl_->text().contains("Jitter"));
            QCOMPARE(w.boost_btn_->text(), QString("Disconnect"));
            QCOMPARE(w.email_edit_->placeholderText(), QString("Email address"));
            QVERIFY(w.overlay_->text().contains("Boosting"));
            QVERIFY(w.elapsed_timer_.isActive());
            QCOMPARE(w.active_since_ms_, now - 4500);
            QCOMPARE(w.content_pages_->currentIndex(), 2);
            QVERIFY(w.boost_active_);
        }
        MainWindow restored(true);
        restored.setLanguage("ru");
        restored.loadUiPrefs();
        QCOMPARE(restored.language_, QString("en"));
        QCOMPARE(restored.nav_catalog_->text(), QString("Games"));
        restored.openCatalog("");
        restored.catalog_search_edit_->setText("Counter");
        restored.setLanguage("ru");
        QCOMPARE(restored.nav_catalog_->text(), QString("Игры"));
        QCOMPARE(restored.catalog_search_edit_->text(), QString("Counter"));
        QCOMPARE(restored.catalog_type_combo_->itemText(0), QString("Все игры"));
        QCOMPARE(restored.content_pages_->currentIndex(), 1);
        restored.setLanguage("invalid");
        QCOMPARE(restored.language_, QString("ru"));
    }

    void liveInstanceTracking() {
        // Two real processes, each holding TCP and UDP sockets. Only the relay
        // reports are synthetic. All connections stay on loopback.
        QProcess first, second;
        for (auto* process : {&first, &second}) {
            process->start(QCoreApplication::applicationFilePath(), {"--instance-fixture"});
            QVERIFY(process->waitForReadyRead(5000));
        }
        const auto a = first.readLine().trimmed().split(' ');
        const auto b = second.readLine().trimmed().split(' ');
        QCOMPARE(a.size(), 3);
        QCOMPARE(b.size(), 3);
        const auto now = monotonic_ms();
        const auto report = [&](char protocol, uint16_t port, uint16_t remote) {
            std::ostringstream out;
            FlowActivity{now - 3600, now}.write(out, now, protocol, htonl(INADDR_LOOPBACK), port,
                                                htonl(INADDR_LOOPBACK), remote);
            return QByteArray::fromStdString(out.str());
        };
        const auto tcp = report('t', a[0].toUShort(), a[1].toUShort());
        const auto udp = report('u', a[2].toUShort(), 22101);
        const auto other = report('u', b[2].toUShort(), 22101);
        const auto title = QFileInfo(QCoreApplication::applicationFilePath()).fileName();
        const GameIdentity selected{title, {}, {}};
        QCOMPARE(detectGameActivity(selected, tcp).instances, 1);
        QCOMPARE(detectGameActivity(selected, udp).instances, 1);
        QCOMPARE(detectGameActivity(selected, tcp + udp).instances, 1);
        QCOMPARE(detectGameActivity(selected, tcp + udp + other).instances, 2);
        QCOMPARE(detectGameActivity(selected, report('t', a[0].toUShort(), 1)).instances, 0);
        QCOMPARE(detectGameActivity({"Other Game", {}, {}}, tcp + udp + other).instances, 0);

        MainWindow w(true);
        w.setLanguage("ru");
        w.selected_game_name_ = title.toStdString();
        w.readBoostLine("[boost-ready] session_id=example");
        w.overlay_btn_->click();
        const QByteArray stats(
            "[stats] tcp_active=6 tcp_total=22 tcp_tx=50B tcp_rx=900B udp_sessions=3 "
            "udp_tx=10 udp_rx=11 flows=");
        w.feedBoostOutput(stats + "\n");
        QCOMPARE(w.hero_status_pill_->text(), QString("Подключено"));
        QVERIFY(w.activity_hint_->text().contains("Ожидаем"));
        QVERIFY(w.overlay_->text().contains("Ожидание игры"));
        QVERIFY(!w.elapsed_timer_.isActive());
        QCOMPARE(w.hero_game_sub_->text(), QString("00:00:00"));
        QVERIFY(w.launcher_panel_->isHidden());
        QCOMPARE(w.activity_hint_->parentWidget(), w.connected_panel_);

        w.feedBoostOutput(stats + tcp + udp + other + "\n");
        QTRY_COMPARE(w.instance_count_, 2);
        QCOMPARE(w.hero_status_pill_->text(), QString("Игра ускоряется"));
        QCOMPARE(w.connectionStatus(), QString("Игра ускоряется"));
        QVERIFY(w.overlay_->text().contains(w.connectionStatus()));
        QVERIFY(w.activity_hint_->text().contains("через GearUP"));
        QVERIFY(!w.overlay_->text().contains("инстанс", Qt::CaseInsensitive));
        QVERIFY(!w.log_view_->toPlainText().contains("инстанс", Qt::CaseInsensitive));
        const auto activeHint = w.activity_hint_->text();
        QVERIFY(w.elapsed_timer_.isActive());
        QCOMPARE(w.active_since_ms_, now - 3600);
        QVERIFY(w.hero_game_sub_->text() != "00:00:00");
        QVERIFY(!w.log_view_->toPlainText().contains("flows="));

        second.closeWriteChannel();
        QVERIFY(second.waitForFinished(3000));
        w.feedBoostOutput(stats + tcp + udp + other + "\n");
        QTRY_COMPARE(w.instance_count_, 1);
        QCOMPARE(w.activity_hint_->text(), activeHint);
        QCOMPARE(w.connectionStatus(), QString("Игра ускоряется"));
        QCOMPARE(w.active_since_ms_, now - 3600);
        w.feedBoostOutput(stats + "\n");
        QCOMPARE(w.instance_count_, 0);
        QVERIFY(!w.elapsed_timer_.isActive());
        QVERIFY(w.played_ms_ >= 3600);
        QCOMPARE(w.hero_status_pill_->text(), QString("Подключено"));
        QVERIFY(w.activity_hint_->text().contains("на паузе"));
        QVERIFY(w.overlay_->text().contains("на паузе"));
        const auto paused = w.played_ms_;
        w.feedBoostOutput(stats + tcp + "\n");
        QTRY_COMPARE(w.instance_count_, 1);
        QCOMPARE(w.played_ms_, paused);
        QVERIFY(w.active_since_ms_ >= w.last_pause_ms_);
        w.last_reply_ms_ = monotonic_ms() - FlowActivity::idle_ms;
        w.refreshPlayTime();
        QCOMPARE(w.instance_count_, 0);
        QVERIFY(!w.elapsed_timer_.isActive());
        w.feedBoostOutput(stats + tcp + "\n");
        w.onBoostFinished(0, QProcess::NormalExit);
        w.workers_.waitForDone();
        QApplication::processEvents();
        QCOMPARE(w.instance_count_, 0);
        QCOMPARE(w.hero_game_sub_->text(), QString("00:00:00"));
        QVERIFY(!w.overlay_->isVisible());
        QVERIFY(!w.launcher_panel_->isHidden());
        first.closeWriteChannel();
        QVERIFY(first.waitForFinished(3000));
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
        w.game_process_names_["game"] = "Example.exe";
        w.smoke_test_ = false;
        w.saveUiPrefs();
        w.smoke_test_ = true;
        MainWindow other(true);
        other.loadUiPrefs();
        QVERIFY(!other.quick_boost_);
        QCOMPARE(other.game_process_names_["game"], QString("Example.exe"));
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

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().contains("--instance-fixture")) {
        QTcpServer server;
        QTcpSocket client;
        QUdpSocket udp;
        if (!server.listen(QHostAddress::LocalHost) || !udp.bind(QHostAddress::AnyIPv4, 0)) return 1;
        client.connectToHost(QHostAddress::LocalHost, server.serverPort());
        if (!client.waitForConnected(3000)) return 2;
        std::cout << client.localPort() << ' ' << server.serverPort() << ' ' << udp.localPort() << std::endl;
        std::cin.get();
        return 0;
    }
    gearup::gui::GuiTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_gui.moc"
