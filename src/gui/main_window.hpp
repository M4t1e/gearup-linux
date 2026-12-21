#pragma once

#include "control_client.hpp"

#include <QMainWindow>
#include <QProcess>

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;

namespace gearup::gui {

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent* event) override;

private slots:
    void onTestHandshake();
    void onOAuthProvider(const QString& provider);
    void onCancelOAuth();
    void onSendEmailCode();
    void onVerifyEmailCode();
    void onLogout();
    void onShowLoginPage();
    void onShowDashboardPage();

    void onRefreshGames();
    void onGameFilterChanged(const QString& text);
    void onGameSelected();
    void onZoneChanged(int index);
    void onRefreshNodes();

    void onToggleBoost();
    void onBoostStdout();
    void onBoostStderr();
    void onBoostFinished(int exitCode, QProcess::ExitStatus exitStatus);

    void onLaunchGenshin();
    void onBrowseCustomGame();
    void onLaunchCustomGame();
    void onCopySteamOptions();

private:
    void setupUi();
    void applyDarkStyle();
    void loadUiPrefs();
    void saveUiPrefs() const;
    void refreshAccountHeader();
    void repopulateGameList();
    void appendLog(const QString& line);
    void setBoostUiState(const QString& statusText, bool active, bool busy);
    void stopBoostProcess(bool waitForExit);
    void joinOAuthThread();
    void runInBackground(std::function<void()> fn);

    static QString findCompanionBinary(const QString& name);
    static QString findHelperScript(const QString& name);
    static QString uiPrefsPath();
    static QString formatBytes(uint64_t bytes);

    SavedSession session_;
    std::vector<GameEntry> all_games_;
    std::vector<GameZone> current_zones_;
    std::vector<RelayNode> current_nodes_;
    std::string selected_gid_;
    std::string selected_game_name_;
    std::string selected_sid_;

    // Header widgets
    QLabel* account_badge_ = nullptr;
    QPushButton* switch_account_btn_ = nullptr;
    QPushButton* logout_btn_ = nullptr;
    QPushButton* test_conn_btn_ = nullptr;

    QStackedWidget* pages_ = nullptr;

    // Login page widgets
    QLabel* oauth_status_label_ = nullptr;
    QLineEdit* oauth_url_edit_ = nullptr;
    QPushButton* oauth_cancel_btn_ = nullptr;
    QLineEdit* email_edit_ = nullptr;
    QLineEdit* email_code_edit_ = nullptr;
    QPushButton* email_send_btn_ = nullptr;
    QPushButton* email_login_btn_ = nullptr;
    QPushButton* back_to_dash_btn_ = nullptr;

    // Dashboard widgets
    QLineEdit* search_edit_ = nullptr;
    QPushButton* refresh_games_btn_ = nullptr;
    QListWidget* games_list_ = nullptr;

    QLabel* selected_game_title_ = nullptr;
    QComboBox* zone_combo_ = nullptr;
    QComboBox* node_combo_ = nullptr;
    QPushButton* refresh_nodes_btn_ = nullptr;

    QPushButton* boost_btn_ = nullptr;
    QLabel* boost_state_label_ = nullptr;
    QLabel* telemetry_label_ = nullptr;

    QPushButton* genshin_btn_ = nullptr;
    QLineEdit* custom_game_edit_ = nullptr;
    QPushButton* browse_game_btn_ = nullptr;
    QPushButton* launch_custom_btn_ = nullptr;
    QPushButton* copy_steam_btn_ = nullptr;

    QPlainTextEdit* log_view_ = nullptr;

    // Async state
    std::atomic<bool> shutting_down_{false};
    std::atomic<bool> cancel_oauth_{false};
    std::atomic<uint64_t> active_zone_req_{0};
    std::atomic<uint64_t> active_node_req_{0};
    std::thread oauth_thread_;
    std::unique_ptr<QProcess> boost_proc_;
    bool boost_active_ = false;
    bool boost_starting_ = false;
};

}  // namespace gearup::gui
