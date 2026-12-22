#pragma once

#include "control_client.hpp"
#include "game_activity.hpp"
#include "widgets.hpp"
#include "steam.hpp"

#include <QMainWindow>
#include <QThreadPool>
#include <QDialog>
#include <QProcess>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QTranslator>
#include <QVariant>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class QAction;
class QMenu;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QHBoxLayout;

namespace gearup::gui {

// Retain source text for live language changes. Game names and user input are never translated.
void setUiText(QWidget* widget, const char* source);
void addUiItem(QComboBox* box, const char* source, const QVariant& key = {});

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(bool smoke_test = false, QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* object, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private slots:
    void onTestHandshake();
    void onOAuthProvider(const QString& provider);
    void onCancelOAuth();
    void onSendEmailCode();
    void onVerifyEmailCode();
    void onLogout();
    void onShowLoginPage();
    void onNavTabChanged(int index);

    void onRefreshGames();
    void onCatalogFilterChanged();

    void onSelectGameByGid(const QString& gid, bool auto_boost = true);

    void onZoneChanged(int index);
    void onNodeFilterChanged(const QString& text);
    void onNodeSelectionChanged(int index);
    void onRefreshNodes();
    void onProbeNodesPing();
    void onRoutingModeChanged(int index);
    void onPingTimerTick();

    void onToggleBoost();
    void onBoostStdout();
    void onBoostStderr();
    void onBoostFinished(int exitCode, QProcess::ExitStatus exitStatus);

    void onBrowseCustomGame();
    void onLaunchCustomGame();
    void onCopySteamOptions();

    void onArtReady(const QString& url, const QPixmap& pix);
    void onTrayActivated(QSystemTrayIcon::ActivationReason reason);
    void onQuitFromTray();

private:
    void setupUi();
    void setupTray();
    friend class GuiTest;
    bool loggedIn() const;
    void addPreferences(QMenu* menu);
    void addLanguageMenu(QMenu* menu);
    void setLanguage(const QString& code);
    void translateInputs();
    void retranslateUi();
    QString zoneLabel(const GameZone& zone) const;
    QString nodeLabel(const RelayNode& node, bool automatic) const;
    void refreshPingLabels();
    void showGameSettings();
    void refreshOverlay();
    void showConnectedLayout(bool connected);
    void checkGameActivity(const QByteArray& flows);
    void updateGameActivity(const GameActivity& activity);
    void refreshPlayTime();
    void updateActivityStatus();
    QString connectionStatus() const;
    void updateGameCards();
    QString cardStatus() const;
    void resetGameSelection();
    void updateLauncherHint();
    void setupLogin();
    void setupHome();
    void setupCatalog();
    void setupBoost();
    void setupLogs();
    void showAccount();
    void showRegions(int current);
    void finishLoginInWorker(uint64_t request, const std::string& uid, const std::string& code,
                             SavedSession device);
    void loginSucceeded(const SavedSession& session);
    void loadCatalog();
    void saveCatalog() const;
    void setFavorite(const QString& gid, bool pin);
    void updateSuggestions();
    void pickSuggestion(int row);
    void changeCatalogPage(int delta);
    void openCatalog(const QString& filter);
    GameCardWidget* createCard(const GameEntry& game, bool large);
    void resetNodes();
    void finishAutoBoost();
    void displayZones(std::vector<GameZone> zones);
    void saveLauncher();
    void feedBoostOutput(const QByteArray& data);
    void readBoostLine(const QString& line);
    void loadUiPrefs();
    void saveUiPrefs() const;
    void refreshAccountHeader();
    void rebuildMyGamesGrid();
    void repopulateCatalogList();
    void repopulateNodeCombo(bool startMonitor = true);
    void refreshHeroBanner();
    void updateRouteSummaryLabel();
    void updateTrayState();
    void appendLog(const QString& line);
    void setBoostUiState(const char* statusText, bool active, bool busy);
    void startBoostProcess(const QString& program, const QStringList& args);
    void stopBoostProcess(bool waitForExit);
    void runInBackground(std::function<void()> fn);
    const GameEntry* findGameByGid(const std::string& gid) const;
    const RelayNode* currentSelectedNode() const;
    QString currentRoutingModeKey() const;

    static QString findCompanionBinary(const QString& name);
    static QString findHelperScript(const QString& name);
    static QString uiPrefsPath();
    static QString activeRoutesPath();
    static QString formatBytes(uint64_t bytes);
    static QString formatRate(double bytesPerSec);

    QTranslator translator_;
    QTranslator qt_translator_;
    QString language_ = "en";
    bool smoke_test_ = false;
    bool really_quit_ = false;
    bool tray_notified_ = false;
    bool pending_auto_boost_ = false;

    QString pending_login_gid_;
    bool pending_login_boost_ = false;
    SteamLibrary steam_;
    QString steam_id_;
    bool remember_region_ = true;
    bool quick_boost_ = true;
    bool tray_on_close_ = true;
    QLabel* overlay_ = nullptr;
    QHash<QString, QString> launcher_paths_;
    QHash<QString, QString> game_process_names_;
    QHash<QString, QString> game_regions_;
    SavedSession session_;
    std::vector<GameEntry> all_games_;
    std::vector<std::string> favorite_gids_;
    std::vector<GameZone> current_zones_;
    std::vector<RelayNode> current_nodes_;
    std::vector<int> filtered_node_indices_;
    std::unordered_map<std::string, int> measured_node_rtt_;  // relay endpoint -> measured TCP ms
    std::vector<std::string> current_vpn_cidrs_;
    std::vector<std::string> current_bypass_cidrs_;
    std::string current_game_ping_ip_;
    uint16_t current_game_ping_port_ = 0;
    std::string current_ip_region_;

    std::string selected_gid_;
    std::string selected_game_name_;
    std::string selected_sid_;
    std::string routing_mode_ = "routes";  // "routes" | "global" | "cgroup"

    // Traffic rate tracking
    uint64_t prev_tcp_tx_ = 0;
    uint64_t prev_tcp_rx_ = 0;
    int64_t prev_stats_ms_ = 0;

    ArtCache* art_cache_ = nullptr;
    QSystemTrayIcon* tray_icon_ = nullptr;
    QAction* tray_show_action_ = nullptr;
    QAction* tray_quit_action_ = nullptr;
    QAction* tray_stop_action_ = nullptr;
    QTimer ping_timer_;

    QDialog* login_ = nullptr;
    uint64_t activity_request_ = 0;
    int instance_count_ = 0;
    int64_t played_ms_ = 0;
    int64_t active_since_ms_ = 0;
    int64_t last_reply_ms_ = 0;
    int64_t last_pause_ms_ = 0;
    QPixmap backdrop_;
    QTimer elapsed_timer_;

    // Login page widgets
    QLabel* oauth_status_label_ = nullptr;
    QLineEdit* oauth_url_edit_ = nullptr;
    QPushButton* oauth_cancel_btn_ = nullptr;
    QLineEdit* email_edit_ = nullptr;
    QLineEdit* email_code_edit_ = nullptr;
    QPushButton* email_send_btn_ = nullptr;
    QPushButton* email_login_btn_ = nullptr;
    QPushButton* back_btn_ = nullptr;
    QPushButton* nav_home_ = nullptr;
    QPushButton* nav_catalog_ = nullptr;
    QPushButton* nav_boost_ = nullptr;
    QPushButton* account_btn_ = nullptr;
    QLabel* vip_badge_ = nullptr;
    QPushButton* guide_btn_ = nullptr;
    QPushButton* membership_btn_ = nullptr;
    QStackedWidget* content_pages_ = nullptr;
    QLineEdit* catalog_search_edit_ = nullptr;
    QListWidget* suggestions_ = nullptr;

    QHBoxLayout* home_row_ = nullptr;
    QPushButton* my_games_btn_ = nullptr;
    std::vector<GameCardWidget*> my_game_cards_;

    QComboBox* catalog_type_combo_ = nullptr;
    QPushButton* catalog_refresh_btn_ = nullptr;
    QLabel* catalog_count_lbl_ = nullptr;
    QLabel* catalog_status_ = nullptr;
    QLabel* catalog_page_lbl_ = nullptr;
    QPushButton* previous_page_ = nullptr;
    QPushButton* next_page_ = nullptr;
    QLabel* catalog_empty_ = nullptr;
    QGridLayout* catalog_grid_ = nullptr;
    std::vector<GameCardWidget*> catalog_cards_;
    std::vector<int> matches_;
    int catalog_page_ = 0;
    bool catalog_loaded_ = false;

    // Page 2: Boost Cockpit
    QLabel* hero_cover_lbl_ = nullptr;
    QLabel* hero_game_title_ = nullptr;
    QLabel* hero_game_sub_ = nullptr;
    QLabel* hero_status_pill_ = nullptr;
    QPushButton* boost_btn_ = nullptr;

    QWidget* route_panel_ = nullptr;
    QWidget* connected_panel_ = nullptr;
    QLabel* connected_region_ = nullptr;
    QLabel* connected_node_ = nullptr;
    QWidget* launcher_panel_ = nullptr;
    QLabel* activity_hint_ = nullptr;
    QPushButton* overlay_btn_ = nullptr;
    QComboBox* mode_combo_ = nullptr;
    QLabel* route_summary_lbl_ = nullptr;
    QComboBox* zone_combo_ = nullptr;
    QLineEdit* node_filter_edit_ = nullptr;
    QComboBox* node_combo_ = nullptr;
    QPushButton* probe_ping_btn_ = nullptr;
    QPushButton* refresh_nodes_btn_ = nullptr;

    std::optional<int> relay_ping_ms_;
    QLabel* ping_big_lbl_ = nullptr;
    QLabel* ping_detail_lbl_ = nullptr;
    PingGraphWidget* ping_graph_ = nullptr;

    QLabel* metric_tcp_val_ = nullptr;
    QLabel* metric_udp_val_ = nullptr;
    QLabel* metric_tx_val_ = nullptr;
    QLabel* metric_rx_val_ = nullptr;

    QLabel* launch_hint_ = nullptr;
    QLineEdit* custom_game_edit_ = nullptr;
    QPushButton* browse_game_btn_ = nullptr;
    QPushButton* launch_custom_btn_ = nullptr;
    QPushButton* copy_steam_btn_ = nullptr;

    // Page 3: Logs & Network
    QPushButton* test_conn_btn_ = nullptr;
    QLabel* net_diag_lbl_ = nullptr;
    QPlainTextEdit* log_view_ = nullptr;

    // Async state
    QThreadPool workers_;
    uint64_t catalog_req_ = 0;
    std::atomic<uint64_t> login_req_{0};
    bool probing_ = false;
    bool stopping_ = false;
    QByteArray stdout_buffer_;
    std::atomic<bool> shutting_down_{false};
    std::atomic<bool> ping_probe_busy_{false};
    std::atomic<uint64_t> active_zone_req_{0};
    std::atomic<uint64_t> active_node_req_{0};
    std::unique_ptr<QProcess> boost_proc_;
    bool boost_active_ = false;
    bool boost_starting_ = false;
};

}  // namespace gearup::gui
