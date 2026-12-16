#ifndef SETTINGSDIALOG_H
#define SETTINGSDIALOG_H

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>

class DownloadScheduleWidget;
class SeedingPolicyWidget;
namespace rats::app {
class Application;
}

/**
 * @brief SettingsDialog - Application settings dialog
 *
 * Tab-based layout with logical grouping:
 * - General: language, theme, tray behavior, autostart, updates
 * - Network: ports, P2P connections, replication, REST API
 * - Indexer: DHT indexer, trackers, spider performance
 * - Filters: name/regex, size, content type filters
 * - Storage: download path, data directory, log size, database cleanup
 */
class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    explicit SettingsDialog(rats::app::Application* app, QWidget* parent = nullptr);
    ~SettingsDialog();

    /**
     * @brief Check if settings requiring restart were changed
     * Returns true only for network ports and data directory changes
     */
    bool needsRestart() const { return needsRestart_; }
    bool migrateNowRequested() const { return migrateNowRequested_; }

private slots:
    void onCheckTorrentsClicked();
    void onCleanTorrentsClicked();
    void runCleanup(bool dryRun);
    void onBrowseDataPath();
    void onAccepted();

protected:
    bool eventFilter(QObject* obj, QEvent* event) override;

private:
    void setupUi();
    QWidget* createGeneralTab();
    QWidget* createNetworkTab();
    QWidget* createIndexerTab();
    QWidget* createFiltersTab();
    QWidget* createStorageTab();
    QWidget* createDownloadsTab();
    QWidget* wrapInScrollArea(QWidget* content);
    void installScrollGuard(QWidget* container);
    void loadSettings();
    bool saveSettings();
    void applySettings(bool migrateNow);
    void updateSearchHistoryButton();
    // The content-type checkboxes as the CSV the config stores ("" = all).
    QString selectedContentTypes() const;
    // The filter widgets as they are right now — sent to `torrent.cleanup` so
    // Check/Clean judge the rules being edited, not the last saved ones.
    QJsonObject currentFilters() const;

    rats::app::Application* app_;
    QString dataDirectory_;

    bool needsRestart_ = false;
    bool migrateNowRequested_ = false;

    // Tab widget
    QTabWidget* tabWidget_;

    // General settings
    QComboBox* languageCombo_;
    QCheckBox* minimizeToTrayCheck_;
    QCheckBox* closeToTrayCheck_;
    QCheckBox* confirmExitCheck_;
    QCheckBox* startMinimizedCheck_;
    QCheckBox* autoStartCheck_;
    QCheckBox* darkModeCheck_;
    QComboBox* fontFamilyCombo_;
    QSpinBox* fontScaleSpin_;
    QCheckBox* checkUpdatesCheck_;
    QCheckBox* searchHistoryCheck_;
    QSpinBox* libraryPageSizeSpin_;
    QPushButton* clearSearchHistoryButton_;

    // Network settings
    QSpinBox* p2pPortSpin_;
    QSpinBox* dhtPortSpin_;
    QSpinBox* httpPortSpin_;
    QCheckBox* restApiCheck_;

    // P2P settings
    QSpinBox* p2pConnectionsSpin_;
    QCheckBox* p2pReplicationCheck_;
    QCheckBox* p2pReplicationServerCheck_;
    QCheckBox* databaseSharingCheck_;

    // Indexer settings
    QCheckBox* indexerCheck_;
    QCheckBox* trackersCheck_;

    // Performance settings
    QSpinBox* walkIntervalSpin_;
    QSpinBox *crawlerConcurrencySpin_, *crawlerPendingSpin_, *crawlerBatchSpin_;
    QLabel* crawlerActivityLabel_;

    // Filter settings
    QSpinBox* maxFilesSpin_;
    QSlider* maxFilesSlider_;
    QLineEdit* regexEdit_;
    QCheckBox* regexNegativeCheck_;
    QCheckBox* adultFilterCheck_;
    QSpinBox* sizeMinSpin_;
    QSpinBox* sizeMaxSpin_;

    // Content type filters
    QCheckBox* videoCheck_;
    QCheckBox* audioCheck_;
    QCheckBox* picturesCheck_;
    QCheckBox* booksCheck_;
    QCheckBox* appsCheck_;
    QCheckBox* archivesCheck_;
    QCheckBox* discsCheck_;

    // Cleanup UI
    QLabel* cleanupProgress_;
    QProgressBar* cleanupProgressBar_;
    QPushButton* checkTorrentsBtn_;
    QPushButton* cleanTorrentsBtn_;

    // Database
    QLineEdit* dataPathEdit_;
    QCheckBox* migrateDataCheck_;

    // Downloads
    QLineEdit* downloadPathEdit_;
    QDoubleSpinBox* downloadLimit_;
    QDoubleSpinBox* uploadLimit_;
    QSpinBox *downloadSlots_, *seedSlots_, *metadataSlots_, *checkingSlots_, *btConnections_, *taskConnections_;
    qint64 downloadPolicyRevision_ = 0;
    DownloadScheduleWidget* schedule_;
    SeedingPolicyWidget* seeding_;
    QDoubleSpinBox* cacheMiB_;

    // Logging
    QSpinBox* logMaxSizeSpin_;
};

#endif // SETTINGSDIALOG_H
