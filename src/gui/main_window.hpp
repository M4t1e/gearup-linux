#pragma once

#include "control_client.hpp"
#include "widgets.hpp"

#include <QMainWindow>
#include <QProcess>
#include <QSystemTrayIcon>
#include <QTimer>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class QAction;
class QButtonGroup;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QToolButton;

namespace gearup::gui {

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(bool smoke_test = false, QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;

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
    void onCatalogItemActivated();
    void onTogglePinSelectedCatalogGame();

    void onSelectGameByGid(const QString& gid, bool switch_to_boost, bool auto_boost = false);
    void onRemoveFavorite(const QString& gid);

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
    void applyNativeKdeTheme();
    void loadUiPrefs();
    void saveUiPrefs() const;
    void refreshAccountHeader();
    void rebuildMyGamesGrid();
    void repopulateCatalogList();
    void repopulateNodeCombo();
    void refreshHeroBanner();
    void updateRouteSummaryLabel();
    void updateTrayState();
    void appendLog(const QString& line);
    void setBoostUiState(const QString& statusText, bool active, bool busy);
    void stopBoostProcess(bool waitForExit);
    void joinOAuthThread();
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

    bool smoke_test_ = false;
    bool really_quit_ = false;
    bool tray_notified_ = false;
    bool pending_auto_boost_ = false;

    SavedSession session_;
    std::vector<GameEntry> all_games_;
    std::vector<std::string> favorite_gids_;
    std::vector<GameZone> current_zones_;
    std::vector<RelayNode> current_nodes_;
    std::vector<int> filtered_node_indices_;
    std::unordered_map<std::string, int> measured_node_rtt_;  // node.id -> measured TCP ms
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
    QAction* tray_stop_action_ = nullptr;
    QTimer ping_timer_;

    // Root pages: 0 = Login, 1 = Main KDE Shell
    QStackedWidget* root_pages_ = nullptr;

    // Login page widgets
    QLabel* oauth_status_label_ = nullptr;
    QLineEdit* oauth_url_edit_ = nullptr;
    QPushButton* oauth_cancel_btn_ = nullptr;
    QLineEdit* email_edit_ = nullptr;
    QLineEdit* email_code_edit_ = nullptr;
    QPushButton* email_send_btn_ = nullptr;
    QPushButton* email_login_btn_ = nullptr;
    QPushButton* back_to_app_btn_ = nullptr;

    // Sidebar widgets
    QButtonGroup* nav_group_ = nullptr;
    QToolButton* nav_my_games_ = nullptr;
    QToolButton* nav_catalog_ = nullptr;
    QToolButton* nav_boost_ = nullptr;
    QToolButton* nav_logs_ = nullptr;
    QLabel* sidebar_user_label_ = nullptr;
    QLabel* sidebar_vip_badge_ = nullptr;
    QPushButton* sidebar_account_btn_ = nullptr;
    QPushButton* sidebar_logout_btn_ = nullptr;

    // Main content stack: 0 = My Games, 1 = Catalog, 2 = Boost Cockpit, 3 = Logs & Network
    QStackedWidget* content_pages_ = nullptr;

    // Page 0: My Games
    QWidget* my_games_grid_host_ = nullptr;
    QGridLayout* my_games_grid_ = nullptr;
    QLabel* my_games_empty_lbl_ = nullptr;
    std::vector<GameCardWidget*> my_game_cards_;

    // Page 1: Catalog
    QLineEdit* catalog_search_edit_ = nullptr;
    QComboBox* catalog_type_combo_ = nullptr;
    QPushButton* catalog_refresh_btn_ = nullptr;
    QPushButton* catalog_pin_btn_ = nullptr;
    QPushButton* catalog_open_btn_ = nullptr;
    QListWidget* catalog_list_ = nullptr;
    QLabel* catalog_count_lbl_ = nullptr;

    // Page 2: Boost Cockpit
    QLabel* hero_cover_lbl_ = nullptr;
    QLabel* hero_game_title_ = nullptr;
    QLabel* hero_game_sub_ = nullptr;
    QLabel* hero_status_pill_ = nullptr;
    BoostActionButton* boost_btn_ = nullptr;

    QComboBox* mode_combo_ = nullptr;
    QLabel* route_summary_lbl_ = nullptr;
    QComboBox* zone_combo_ = nullptr;
    QLineEdit* node_filter_edit_ = nullptr;
    QComboBox* node_combo_ = nullptr;
    QPushButton* probe_ping_btn_ = nullptr;
    QPushButton* refresh_nodes_btn_ = nullptr;

    QLabel* ping_big_lbl_ = nullptr;
    QLabel* ping_detail_lbl_ = nullptr;
    PingGraphWidget* ping_graph_ = nullptr;

    QLabel* metric_tcp_val_ = nullptr;
    QLabel* metric_udp_val_ = nullptr;
    QLabel* metric_tx_val_ = nullptr;
    QLabel* metric_rx_val_ = nullptr;

    QLineEdit* custom_game_edit_ = nullptr;
    QPushButton* browse_game_btn_ = nullptr;
    QPushButton* launch_custom_btn_ = nullptr;
    QPushButton* copy_steam_btn_ = nullptr;

    // Page 3: Logs & Network
    QPushButton* test_conn_btn_ = nullptr;
    QLabel* net_diag_lbl_ = nullptr;
    QPlainTextEdit* log_view_ = nullptr;

    // Async state
    std::atomic<bool> shutting_down_{false};
    std::atomic<bool> cancel_oauth_{false};
    std::atomic<bool> ping_probe_busy_{false};
    std::atomic<uint64_t> active_zone_req_{0};
    std::atomic<uint64_t> active_node_req_{0};
    std::thread oauth_thread_;
    std::unique_ptr<QProcess> boost_proc_;
    bool boost_active_ = false;
    bool boost_starting_ = false;
};

}  // namespace gearup::gui
