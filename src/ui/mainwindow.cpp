#include "mainwindow.h"
#include "adultmodeunlockgesture.h"
#include "searchresultmodel.h"
#include "theme.h"
#include "torrentdetailspanel.h"
#include "torrentitemdelegate.h"
#include "torrentmenu.h"
#include "version.h"

// Tab widgets
#include "activitywidget.h"
#include "downloadswidget.h"
#include "favoriteswidget.h"
#include "feedwidget.h"
#include "toptorrentswidget.h"
#include "torrentlibrarywidget.h"
#include "torrentfileswidget.h"
#include "torrentimportdialog.h"

// Settings dialog
#include "settingsdialog.h"

// Layered application + services
#include "app/application.h"
#include "app/config_store.h"
#include "app/favorites_store.h"
#include "app/search_history_store.h"
#include "app/translation_manager.h"
#include "common/result.h"
#include "data/torrent_repository.h"
#include "domain/content.h"
#include "domain/torrent_codec.h"
#include "format.h"
#include "net/crawler.h"
#include "net/p2p_transport.h"
#include "peer/peer_api.h"
#include "rest/api_router.h"
#include "services/database_sync_service.h"
#include "services/download_service.h"
#include "services/indexing_service.h"
#include "services/magnet_importer.h"
#include "services/torrent_file_importer.h"
#include "services/migration_service.h"
#include "services/peer_registry.h"
#include "services/search_service.h"
#include "services/torrent_creator.h"
#include "services/torrent_exporter.h"
#include "services/update_service.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCompleter>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressBar>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStringListModel>
#include <QStyle>
#include <QSysInfo>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTableView>
#include <QTextEdit>
#include <QTimer>
#include <QUuid>
#include <QToolButton>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <utility>

using rats::Result;
using rats::domain::AdultContentMode;
using rats::domain::SearchHit;
using rats::domain::Torrent;
using rats::service::SearchService;
using rats::service::UpdateService;
namespace codec = rats::domain::codec;

MainWindow::MainWindow(rats::app::Application* app, QWidget* parent)
    : QMainWindow(parent), app_(app), trayIcon(nullptr), trayMenu(nullptr)
{
    // The Application is already started by main(); MainWindow only wires UI.
    rats::app::ConfigStore* config = app_->config();

    // Check if user has accepted the agreement before showing the main UI.
    if (config && !config->agreementAccepted()) {
        if (!showAgreementDialog()) {
            // User declined - schedule application exit (main() owns app_->stop()).
            QTimer::singleShot(0, qApp, &QApplication::quit);
            return;
        }
    }

    setWindowTitle(tr("Rats Search Adv %1 - BitTorrent P2P Search Engine").arg(RATSSEARCH_VERSION_STRING));
    resize(1400, 900); // default size; loadSettings() replaces it with the saved geometry
    setWindowIcon(QIcon(":/images/icon.png"));
    setAcceptDrops(true); // drag & drop .torrent files

    applyTheme(config ? config->darkMode() : false);
    setupUi();
    setupMenuBar();
    setupStatusBar();
    setupSystemTray();

    // After the widgets it restores exist, and before connectSignals(): restoring
    // the search combos and filters must not fire a search.
    loadSettings();

    // Hand the running application to every tab/panel, then wire the signals.
    wireWidgets();
    connectSignals();

    // Seed the status bar from live state. The transport starts before the window
    // exists (and the agreement dialog above spins a nested event loop), so peers
    // may already be connected: peerCountChanged only fires on a change, and every
    // emit before connectSignals() is lost.
    if (app_->torrents()) {
        cachedTorrentCount_ = app_->torrents()->statistics().torrents;
    }
    if (app_->peers()) {
        cachedRemoteTorrentCount_ = app_->peers()->remoteTorrentsCount();
    }
    if (app_->transport()) {
        onPeerCountChanged(app_->transport()->peerCount());
    }
    updateStatusBar();
    refreshP2PStatus();
    updateNetworkStatus();

    // Kick off a startup update check if enabled.
    if (config && config->checkUpdatesOnStartup() && app_->updates()) {
        QTimer::singleShot(5000, this, [this]() { app_->updates()->checkForUpdates(); });
    }
}

MainWindow::~MainWindow()
{
    saveSettings();
    // Service lifecycle is owned by main()/Application — nothing to stop here.
}

void MainWindow::applyTheme(bool darkMode)
{
    rats::ui::Theme& theme = rats::ui::Theme::instance();
    if (rats::app::ConfigStore* config = app_->config()) {
        theme.setFont(config->uiFontFamily(), config->uiFontScale());
    }
    theme.setDark(darkMode);
    setStyleSheet(theme.styleSheet());
    // The tray menu is a top-level window that copied the sheet once.
    if (trayMenu) {
        trayMenu->setStyleSheet(styleSheet());
    }
}

void MainWindow::setupUi()
{
    QWidget* centralWidget = new QWidget(this);
    setCentralWidget(centralWidget);

    QVBoxLayout* mainLayout = new QVBoxLayout(centralWidget);
    mainLayout->setContentsMargins(16, 16, 16, 16);
    mainLayout->setSpacing(12);

    // Search bar section
    QWidget* searchSection = new QWidget();
    searchSection->setObjectName("searchSection");
    QHBoxLayout* searchLayout = new QHBoxLayout(searchSection);
    searchLayout->setContentsMargins(12, 8, 12, 8);
    searchLayout->setSpacing(12);

    QLabel* logoLabel = new QLabel("🐀");
    logoLabel->setObjectName("logoLabel");
    adultModeUnlock_ = new AdultModeUnlockGesture(logoLabel, [this] {
        if (app_->config()->unlockDesktopAdultModes())
            return true;
        showStatusMessage(tr("Could not save the adult content unlock."), 5000);
        return false;
    });
    searchLayout->addWidget(logoLabel);

    QLabel* titleLabel = new QLabel("Rats Search Adv");
    titleLabel->setObjectName("titleLabel");
    searchLayout->addWidget(titleLabel);

    searchLayout->addSpacing(20);

    searchLineEdit = new QLineEdit(this);
    searchLineEdit->setPlaceholderText(tr("Search for torrents..."));
    searchLineEdit->setMinimumHeight(44);
    searchLineEdit->setMinimumWidth(400);
    QFont searchFont = searchLineEdit->font();
    searchFont.setPointSize(12);
    searchLineEdit->setFont(searchFont);

    searchButton = new QPushButton(tr("Search"), this);
    searchButton->setMinimumSize(120, 44);
    searchButton->setDefault(true);
    searchButton->setCursor(Qt::PointingHandCursor);

    // Content-type filter. The data strings are the canonical wire names from
    // domain::ContentType, passed straight through to the repository filter.
    typeComboBox = new QComboBox(this);
    typeComboBox->addItem(tr("All types"), "");
    typeComboBox->addItem(tr("Video"), "video");
    typeComboBox->addItem(tr("Audio"), "audio");
    typeComboBox->addItem(tr("Games"), "games");
    typeComboBox->addItem(tr("Software"), "software");
    typeComboBox->addItem(tr("Books"), "books");
    typeComboBox->addItem(tr("Pictures"), "pictures");
    typeComboBox->addItem(tr("Archives"), "archive");
    typeComboBox->setMinimumHeight(44);
    typeComboBox->setToolTip(tr("Filter results by content type"));

    adultModeCombo_ = new QComboBox(this);
    adultModeCombo_->setObjectName(QStringLiteral("adultContentMode"));
    adultModeCombo_->setAccessibleName(tr("Adult content mode"));
    adultModeCombo_->addItem(tr("Hide adult content"), static_cast<int>(AdultContentMode::Hide));
    adultModeCombo_->addItem(tr("All content"), static_cast<int>(AdultContentMode::All));
    adultModeCombo_->addItem(tr("Adult content only"), static_cast<int>(AdultContentMode::Only));
    adultModeCombo_->hide();

    fuzzySearchCheckBox = new QCheckBox(tr("Fuzzy"), this);
    fuzzySearchCheckBox->setObjectName(QStringLiteral("fuzzySearchCheckBox"));
    fuzzySearchCheckBox->setToolTip(tr("Include results with one typo in a search word"));
    fuzzySearchCheckBox->setCursor(Qt::PointingHandCursor);

    sortComboBox = new QComboBox(this);
    sortComboBox->addItem(tr("Sort: Seeders ↓"), "seeders_desc");
    sortComboBox->addItem(tr("Sort: Seeders ↑"), "seeders_asc");
    sortComboBox->addItem(tr("Sort: Size ↓"), "size_desc");
    sortComboBox->addItem(tr("Sort: Size ↑"), "size_asc");
    sortComboBox->addItem(tr("Sort: Date ↓"), "added_desc");
    sortComboBox->addItem(tr("Sort: Date ↑"), "added_asc");
    sortComboBox->addItem(tr("Sort: Name A-Z"), "name_asc");
    sortComboBox->addItem(tr("Sort: Name Z-A"), "name_desc");
    sortComboBox->setMinimumHeight(44);

    setupSearchHistory();

    setupSearchFilters();

    searchLayout->addWidget(searchLineEdit, 1);
    searchLayout->addWidget(typeComboBox);
    searchLayout->addWidget(filtersButton);
    searchLayout->addWidget(adultModeCombo_);
    searchLayout->addWidget(fuzzySearchCheckBox);
    searchLayout->addWidget(sortComboBox);
    searchLayout->addWidget(searchButton);

    mainLayout->addWidget(searchSection);

    // Vertical splitter: content area on top, files panel at bottom
    verticalSplitter = new QSplitter(Qt::Vertical, this);
    verticalSplitter->setHandleWidth(3);

    // Horizontal splitter for tabs + details panel
    mainSplitter = new QSplitter(Qt::Horizontal, this);
    mainSplitter->setHandleWidth(2);

    tabWidget = new QTabWidget(this);
    tabWidget->setDocumentMode(false);

    // Search results tab
    QWidget* searchTab = new QWidget();
    QVBoxLayout* searchTabLayout = new QVBoxLayout(searchTab);
    searchTabLayout->setContentsMargins(0, 8, 0, 0);

    resultsTableView = new QTableView(this);
    searchResultModel = new SearchResultModel(this);
    searchResultsFilter_ = new SearchResultsFilter(app_->favorites(), this);
    searchResultsFilter_->setSourceModel(searchResultModel);
    remoteResultsTimer_ = new QTimer(this);
    remoteResultsTimer_->setInterval(50);
    remoteResultsTimer_->setSingleShot(true);
    connect(remoteResultsTimer_, &QTimer::timeout, this, [this] {
        auto results = std::exchange(pendingRemoteResults_, {});
        results.removeIf([this](const auto& hit) { return !torrentVisibleForSearch(hit.torrent); });
        searchResultModel->addResults(results);
    });
    torrentDelegate = new TorrentItemDelegate(this);

    resultsTableView->setModel(searchResultsFilter_);
    resultsTableView->setItemDelegate(torrentDelegate);
    resultsTableView->setSelectionBehavior(QAbstractItemView::SelectRows);
    resultsTableView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    resultsTableView->setAlternatingRowColors(true);
    resultsTableView->setSortingEnabled(true);
    resultsTableView->horizontalHeader()->setStretchLastSection(true);
    resultsTableView->verticalHeader()->setVisible(false);
    resultsTableView->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    resultsTableView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    resultsTableView->setShowGrid(false);
    resultsTableView->setContextMenuPolicy(Qt::CustomContextMenu);
    resultsTableView->setMouseTracking(true);

    resultsTableView->setColumnWidth(0, 550); // Name
    resultsTableView->setColumnWidth(1, 100); // Size
    resultsTableView->setColumnWidth(2, 80); // Seeders
    resultsTableView->setColumnWidth(3, 80); // Leechers
    resultsTableView->setColumnWidth(4, 120); // Date

    auto* searchActions = new QHBoxLayout;
    hideFavoritesCheckBox = new QCheckBox(tr("Hide favorited torrents"), searchTab);
    searchActions->addWidget(hideFavoritesCheckBox);
    searchActions->addStretch();
    addSelectedFavoritesButton = new QPushButton(tr("Add selected to Favorites"), searchTab);
    addSelectedFavoritesButton->setEnabled(false);
    searchActions->addWidget(addSelectedFavoritesButton);
    searchTabLayout->addLayout(searchActions);
    searchTabLayout->addWidget(resultsTableView);
    tabWidget->addTab(searchTab, tr("Search Results"));

    libraryWidget_ = new TorrentLibraryWidget(this);
    tabWidget->addTab(libraryWidget_, tr("Torrent Library"));

    topTorrentsWidget = new TopTorrentsWidget(this);
    tabWidget->addTab(topTorrentsWidget, tr("🔥 Top"));

    feedWidget = new FeedWidget(this);
    tabWidget->addTab(feedWidget, tr("📰 Feed"));

    downloadsWidget = new DownloadsWidget(this);
    tabWidget->addTab(downloadsWidget, tr("📥 Downloads"));

    activityWidget = new ActivityWidget(this);
    tabWidget->addTab(activityWidget, tr("⚡ Activity"));

    favoritesWidget = new FavoritesWidget(this);
    tabWidget->addTab(favoritesWidget, tr("⭐ Favorites"));

    mainSplitter->addWidget(tabWidget);

    // Right side - Details panel
    detailsPanel = new TorrentDetailsPanel(this);
    detailsPanel->setMinimumWidth(280);
    detailsPanel->setMinimumHeight(150);
    detailsPanel->hide();

    mainSplitter->addWidget(detailsPanel);
    mainSplitter->setSizes(detailsSplitterSizes_);

    verticalSplitter->addWidget(mainSplitter);

    // Bottom panel - Files widget
    filesWidget = new TorrentFilesWidget(this);
    filesWidget->setMinimumHeight(120);
    filesWidget->hide();
    verticalSplitter->addWidget(filesWidget);

    mainLayout->addWidget(verticalSplitter, 1);

    // Remember where the user drags the splitters. A pane collapsed to 0 is not
    // remembered: restored at 0 it would look like the panel had disappeared.
    auto rememberSizes = [](QSplitter* splitter, QList<int>& sizes) {
        const QList<int> current = splitter->sizes();
        if (!current.contains(0))
            sizes = current;
    };
    connect(mainSplitter, &QSplitter::splitterMoved, this,
        [this, rememberSizes](int, int) { rememberSizes(mainSplitter, detailsSplitterSizes_); });
    connect(verticalSplitter, &QSplitter::splitterMoved, this,
        [this, rememberSizes](int, int) { rememberSizes(verticalSplitter, filesSplitterSizes_); });
    syncDesktopAdultContent();
}

void MainWindow::setupMenuBar()
{
    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));

    QAction* addTorrentAction = fileMenu->addAction(tr("Import .torrent &files..."));
    addTorrentAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_O));
    addTorrentAction->setToolTip(tr("Add .torrent files to the search index"));
    connect(addTorrentAction, &QAction::triggered, this, &MainWindow::addTorrentFile);
    fileMenu->addAction(tr("Import a .torrent &folder..."), this, &MainWindow::addTorrentDirectory);
    fileMenu->addAction(tr("Import &magnet links..."), this, &MainWindow::addMagnetLinks);

    QAction* createTorrentAction = fileMenu->addAction(tr("🔨 &Create Torrent..."));
    createTorrentAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N));
    createTorrentAction->setToolTip(tr("Create a torrent from a file or folder and start seeding"));
    connect(createTorrentAction, &QAction::triggered, this, &MainWindow::createTorrent);

    fileMenu->addSeparator();

    QAction* exportDbAction = fileMenu->addAction(tr("📦 &Export Database..."));
    exportDbAction->setToolTip(tr("Write the whole search index to a file you can share"));
    connect(exportDbAction, &QAction::triggered, this, &MainWindow::exportDatabase);

    QAction* importDbAction = fileMenu->addAction(tr("📂 &Import Database..."));
    importDbAction->setToolTip(tr("Merge a database file from another user into your index"));
    connect(importDbAction, &QAction::triggered, this, &MainWindow::importDatabase);

    QAction* pullDbAction = fileMenu->addAction(tr("🌐 Download Database from &Peer..."));
    pullDbAction->setToolTip(tr("Ask a connected peer to send you its whole index"));
    connect(pullDbAction, &QAction::triggered, this, &MainWindow::pullDatabaseFromPeer);

    fileMenu->addSeparator();

    QAction* settingsAction = fileMenu->addAction(tr("&Settings"));
    connect(settingsAction, &QAction::triggered, this, &MainWindow::showSettings);

    fileMenu->addSeparator();

    QAction* quitAction = fileMenu->addAction(tr("&Quit"));
    quitAction->setShortcut(QKeySequence::Quit);
    connect(quitAction, &QAction::triggered, this, &QMainWindow::close);

    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));

    QAction* checkUpdateAction = helpMenu->addAction(tr("Check for &Updates..."));
    connect(checkUpdateAction, &QAction::triggered, this, &MainWindow::checkForUpdates);

    QAction* changelogAction = helpMenu->addAction(tr("📋 &Changelog"));
    connect(changelogAction, &QAction::triggered, this, &MainWindow::showChangelog);

    helpMenu->addSeparator();

    QAction* reportBugAction = helpMenu->addAction(tr("🐛 &Report a Bug..."));
    reportBugAction->setToolTip(tr("Open a bug report on GitHub"));
    connect(reportBugAction, &QAction::triggered, this, &MainWindow::reportBug);

    QAction* featureAction = helpMenu->addAction(tr("💡 Request a &Feature..."));
    featureAction->setToolTip(tr("Suggest a new feature on GitHub"));
    connect(featureAction, &QAction::triggered, this, &MainWindow::requestFeature);

    helpMenu->addSeparator();

    QAction* aboutAction = helpMenu->addAction(tr("&About"));
    connect(aboutAction, &QAction::triggered, this, &MainWindow::showAbout);
}

void MainWindow::setupStatusBar()
{
    p2pStatusLabel = new QLabel();
    p2pStatusLabel->setTextFormat(Qt::RichText);
    p2pState_ = P2PState::NotStarted;
    paintP2PIndicator();

    peerCountLabel = new QLabel(tr("👥 Peers: %1").arg(0));
    dhtNodeCountLabel = new QLabel(tr("🌐 DHT: %1").arg(0));
    torrentCountLabel = new QLabel(tr("📦 Torrents: %1").arg(0));
    spiderStatusLabel = new QLabel();
    refreshSpiderStatus();

    // Transient status text gets its own slot at the right end of the bar. It is
    // free to shrink (Ignored policy + elision) so a long torrent name never
    // pushes the counters around, and nothing here ever calls
    // QStatusBar::showMessage(), which would hide the counters instead.
    statusMessageLabel = new QLabel();
    statusMessageLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    statusMessageLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

    statusMessageTimer_ = new QTimer(this);
    statusMessageTimer_->setSingleShot(true);
    connect(statusMessageTimer_, &QTimer::timeout, this, &MainWindow::clearStatusMessage);

    statusBar()->addWidget(p2pStatusLabel);
    statusBar()->addWidget(peerCountLabel);
    statusBar()->addWidget(dhtNodeCountLabel);
    statusBar()->addWidget(torrentCountLabel);
    statusBar()->addWidget(spiderStatusLabel);
    statusBar()->addWidget(statusMessageLabel, 1);

    // Periodic network status refresh (DHT node count etc.)
    statusUpdateTimer_ = new QTimer(this);
    connect(statusUpdateTimer_, &QTimer::timeout, this, &MainWindow::updateNetworkStatus);
    statusUpdateTimer_->start(30000);
}

void MainWindow::showStatusMessage(const QString& message, int timeoutMs)
{
    if (!statusMessageLabel)
        return;

    statusMessageText_ = message;
    statusMessageLabel->setToolTip(message);
    updateStatusMessageElide();

    if (timeoutMs > 0)
        statusMessageTimer_->start(timeoutMs);
    else
        statusMessageTimer_->stop();
}

void MainWindow::clearStatusMessage()
{
    statusMessageText_.clear();
    if (statusMessageLabel) {
        statusMessageLabel->clear();
        statusMessageLabel->setToolTip(QString());
    }
}

void MainWindow::updateStatusMessageElide()
{
    if (!statusMessageLabel)
        return;

    const int width = statusMessageLabel->width();
    if (width <= 0 || statusMessageText_.isEmpty()) {
        statusMessageLabel->setText(statusMessageText_);
        return;
    }
    statusMessageLabel->setText(
        statusMessageLabel->fontMetrics().elidedText(statusMessageText_, Qt::ElideRight, width));
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    // The message slot shrinks with the window — re-elide so the counters to its
    // left keep their space.
    updateStatusMessageElide();
}

void MainWindow::wireWidgets()
{
    // Every tab/panel reaches its services through the shared Application.
    if (topTorrentsWidget)
        topTorrentsWidget->setApplication(app_);
    libraryWidget_->setApplication(app_);
    if (feedWidget)
        feedWidget->setApplication(app_);
    if (downloadsWidget)
        downloadsWidget->setApplication(app_);
    if (activityWidget)
        activityWidget->setApplication(app_);
    if (favoritesWidget)
        favoritesWidget->setApplication(app_);
    if (detailsPanel)
        detailsPanel->setApplication(app_);
    if (filesWidget)
        filesWidget->setApplication(app_);
}

void MainWindow::connectSignals()
{
    connectSearchSignals();
    connectTabSignals();
    connectDetailsSignals();
    connectServiceSignals();
    connectPeerSignals();

    // Immediate settings application.
    // Language changes are handled by Application, which owns the translators.
    if (rats::app::ConfigStore* config = app_->config()) {
        connect(config, &rats::app::ConfigStore::darkModeChanged, this, &MainWindow::onDarkModeChanged);
        connect(config, &rats::app::ConfigStore::configChanged, this, [this, config](const QStringList& keys) {
            if (keys.contains(QStringLiteral("uiFontFamily")) || keys.contains(QStringLiteral("uiFontScale"))) {
                qInfo() << "Interface font changed to" << config->uiFontFamily() << config->uiFontScale() << "%";
                applyTheme(config->darkMode());
            }
        });
    }
}

void MainWindow::connectSearchSignals()
{
    connect(searchButton, &QPushButton::clicked, this, &MainWindow::onSearchButtonClicked);
    connect(searchLineEdit, &QLineEdit::returnPressed, this, &MainWindow::onSearchButtonClicked);
    connect(searchLineEdit, &QLineEdit::textChanged, this, &MainWindow::onSearchTextChanged);
    connect(searchLineEdit, &QWidget::customContextMenuRequested, this, &MainWindow::showSearchContextMenu);
    if (app_ && app_->searchHistory()) {
        connect(app_->searchHistory(), &rats::app::SearchHistoryStore::historyChanged, this,
            &MainWindow::refreshSearchHistory);
    }
    connect(sortComboBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onSortOrderChanged);

    // Changing a filter re-runs the current query so results update in place.
    connect(typeComboBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!currentSearchQuery_.isEmpty())
            performSearch(currentSearchQuery_);
    });
    // Adjusting a range re-runs the query when the popup closes, not on every
    // keystroke inside it — a spin box passes through a dozen values on the way
    // to the one the user means.
    connect(filtersMenu, &QMenu::aboutToShow, this, [this]() { filtersOnOpen_ = currentSearchFilters(); });
    connect(filtersMenu, &QMenu::aboutToHide, this, [this]() {
        if (currentSearchFilters() == filtersOnOpen_ || currentSearchQuery_.isEmpty())
            return;
        performSearch(currentSearchQuery_);
    });
    connect(adultModeCombo_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0 || !app_->config())
            return;
        const auto mode = static_cast<AdultContentMode>(adultModeCombo_->itemData(index).toInt());
        if (!app_->config()->setDesktopAdultMode(mode)) {
            syncDesktopAdultContent();
            showStatusMessage(tr("Could not save the adult content mode."), 5000);
        }
    });
    if (app_->config()) {
        connect(app_->config(), &rats::app::ConfigStore::configChanged, this, [this](const QStringList& keys) {
            if (keys.contains(QStringLiteral("desktopAdultMode")) || keys.contains(QStringLiteral("desktopAdultModesUnlocked")))
                syncDesktopAdultContent();
        });
    }
    connect(fuzzySearchCheckBox, &QCheckBox::toggled, this, [this] {
        if (!currentSearchQuery_.isEmpty())
            performSearch(currentSearchQuery_);
    });

    connect(resultsTableView->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
        [this](const QModelIndex& current, const QModelIndex&) { onTorrentSelected(current); });
    connect(resultsTableView->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        addSelectedFavoritesButton->setEnabled(resultsTableView->selectionModel()->hasSelection());
    });
    connect(searchResultsFilter_, &QAbstractItemModel::modelReset, this, [this] {
        addSelectedFavoritesButton->setEnabled(false);
    });
    connect(hideFavoritesCheckBox, &QCheckBox::toggled, searchResultsFilter_, &SearchResultsFilter::setHideFavorites);
    searchResultsFilter_->setHideFavorites(hideFavoritesCheckBox->isChecked());
    connect(addSelectedFavoritesButton, &QPushButton::clicked, this, &MainWindow::addSelectedSearchFavorites);
    if (app_->favorites())
        connect(app_->favorites(), &rats::app::FavoritesStore::saveFailed, this, [this](const QString& error) {
            showStatusMessage(tr("Could not save favorites: %1").arg(error), 6000);
        });
    connect(resultsTableView, &QTableView::doubleClicked, this, &MainWindow::onTorrentDoubleClicked);
    connect(resultsTableView, &QTableView::customContextMenuRequested, this, &MainWindow::showTorrentContextMenu);
}

void MainWindow::connectTabSignals()
{
    connect(tabWidget, &QTabWidget::currentChanged, this, &MainWindow::onTabChanged);

    // Every torrent-table / activity tab exposes the same three signals (payload
    // is rats::domain::Torrent). Selecting shows the details panel and remembers
    // the selection per tab so switching back can restore it.

    connect(libraryWidget_, &TorrentLibraryWidget::torrentSelected, this, [this](const Torrent& torrent) {
        tabSelection_[libraryWidget_] = torrent;
        showTorrentDetails(torrent);
    });
    connect(libraryWidget_, &TorrentLibraryWidget::torrentDoubleClicked, this, &MainWindow::openMagnetLink);
    connect(libraryWidget_, &TorrentLibraryWidget::exportTorrentRequested, this, &MainWindow::exportTorrentToFile);
    connect(libraryWidget_, &TorrentLibraryWidget::statusMessage, this, &MainWindow::showStatusMessage);
    connect(libraryWidget_, &TorrentLibraryWidget::metadataRefreshed, this, [this] {
        if (!currentSearchQuery_.isEmpty())
            performSearch(currentSearchQuery_, false);
    });
    connect(libraryWidget_, &TorrentLibraryWidget::pageChanging, this, [this] {
        tabSelection_.remove(libraryWidget_);
        if (tabWidget->currentWidget() == libraryWidget_)
            onDetailsPanelCloseRequested();
    });
    connect(app_->torrents(), &rats::data::TorrentRepository::exclusionsChanged, this, [this] {
        const auto hidden = [this](const QString& hash) { return app_->torrents()->isExcluded(hash); };
        pendingRemoteResults_.removeIf([&](const auto& hit) { return hidden(hit.torrent.hash); });
        for (auto it = tabSelection_.begin(); it != tabSelection_.end();) {
            if (hidden(it.value().hash))
                it = tabSelection_.erase(it);
            else
                ++it;
        }
        if (hidden(detailsPanel->currentHash()))
            onDetailsPanelCloseRequested();
        QVector<SearchHit> visible;
        const int count = searchResultModel->resultCount();
        for (int row = 0; row < count; ++row) {
            auto hit = searchResultModel->getHit(row);
            if (!hidden(hit.torrent.hash))
                visible.append(std::move(hit));
        }
        if (visible.size() != count)
            searchResultModel->setResults(visible);
    });

    // Top torrents
    connect(topTorrentsWidget, &TopTorrentsWidget::torrentSelected, this, [this](const Torrent& t) {
        tabSelection_[topTorrentsWidget] = t;
        showTorrentDetails(t);
    });
    connect(topTorrentsWidget, &TopTorrentsWidget::torrentDoubleClicked, this, &MainWindow::openMagnetLink);
    connect(topTorrentsWidget, &TopTorrentsWidget::exportTorrentRequested, this, &MainWindow::exportTorrentToFile);

    // Feed
    connect(feedWidget, &FeedWidget::torrentSelected, this, [this](const Torrent& t) {
        tabSelection_[feedWidget] = t;
        showTorrentDetails(t);
    });
    connect(feedWidget, &FeedWidget::torrentDoubleClicked, this, &MainWindow::openMagnetLink);
    connect(feedWidget, &FeedWidget::exportTorrentRequested, this, &MainWindow::exportTorrentToFile);

    // Activity
    connect(activityWidget, &ActivityWidget::torrentSelected, this, [this](const Torrent& t) {
        tabSelection_[activityWidget] = t;
        showTorrentDetails(t);
    });
    connect(activityWidget, &ActivityWidget::torrentDoubleClicked, this, &MainWindow::openMagnetLink);
    connect(activityWidget, &ActivityWidget::exportTorrentRequested, this, &MainWindow::exportTorrentToFile);

    // Favorites
    connect(favoritesWidget, &FavoritesWidget::torrentSelected, this, [this](const Torrent& t) {
        tabSelection_[favoritesWidget] = t;
        if (tabWidget->currentWidget() != favoritesWidget)
            return;
        if (t.isValid())
            showTorrentDetails(t);
        else {
            ++filesRequestId_;
            detailsPanel->hide();
            filesWidget->clear();
            filesWidget->hide();
        }
    });
    connect(favoritesWidget, &FavoritesWidget::torrentDoubleClicked, this, &MainWindow::openMagnetLink);
    connect(favoritesWidget, &FavoritesWidget::exportTorrentRequested, this, &MainWindow::exportTorrentToFile);

    // Activity tab: "Top" shortcut button switches to the Top tab.
    connect(activityWidget, &ActivityWidget::navigateToTop, this,
        [this]() { tabWidget->setCurrentWidget(topTorrentsWidget); });
}

void MainWindow::connectDetailsSignals()
{
    connect(detailsPanel, &TorrentDetailsPanel::closeRequested, this, &MainWindow::onDetailsPanelCloseRequested);
    connect(detailsPanel, &TorrentDetailsPanel::downloadRequested, this, &MainWindow::onDownloadRequested);
    connect(detailsPanel, &TorrentDetailsPanel::goToDownloadsRequested, this,
        [this]() { tabWidget->setCurrentWidget(downloadsWidget); });
    connect(detailsPanel, &TorrentDetailsPanel::downloadCancelRequested, this, [this](const QString& hash) {
        if (app_->downloads()) {
            app_->downloads()->remove(hash, /*saveResumeData*/ false);
            showStatusMessage(tr("Download cancelled"), 2000);
        }
    });
}

void MainWindow::connectServiceSignals()
{
    // Transport: peer count + P2P indicator state.
    if (app_->transport()) {
        auto* transport = app_->transport();
        connect(transport, &rats::net::P2PTransport::peerCountChanged, this, &MainWindow::onPeerCountChanged);
        connect(transport, &rats::net::P2PTransport::started, this, [this]() { refreshP2PStatus(); });
        connect(transport, &rats::net::P2PTransport::stopped, this, [this]() { refreshP2PStatus(); });
        connect(
            transport, &rats::net::P2PTransport::peerConnected, this, [this](const QString&) { refreshP2PStatus(); });
        connect(transport, &rats::net::P2PTransport::peerDisconnected, this, [this](const QString&) {
            if (app_->peers())
                cachedRemoteTorrentCount_ = app_->peers()->remoteTorrentsCount();
            updateStatusBar();
            refreshP2PStatus();
        });
    }

    // Peer registry: swarm-wide torrent totals.
    if (app_->peers()) {
        connect(app_->peers(), &rats::service::PeerRegistry::peerStatsReceived, this,
            [this](const QString&, const rats::domain::PeerStats&) {
                cachedRemoteTorrentCount_ = app_->peers()->remoteTorrentsCount();
                updateStatusBar();
            });
    }

    // Repository statistics drive the local torrent count authoritatively.
    if (app_->torrents()) {
        connect(app_->torrents(), &rats::data::TorrentRepository::statisticsChanged, this,
            [this](qint64 torrents, qint64, qint64) {
                cachedTorrentCount_ = torrents;
                updateStatusBar();
            });
    }

    // Crawler status text.
    if (app_->crawler()) {
        connect(app_->crawler(), &rats::net::Crawler::statusChanged, this, &MainWindow::refreshSpiderStatus);
        connect(app_->crawler(), &rats::net::Crawler::metadataActivityChanged, this, &MainWindow::refreshSpiderStatus);
    }

    // New torrents indexed (from any source) update the status message.
    if (app_->indexing()) {
        connect(app_->indexing(), &rats::service::IndexingService::torrentIndexed, this, &MainWindow::onTorrentIndexed);
    }

    // Update service: surface availability / progress / errors.
    if (app_->updates()) {
        auto* updates = app_->updates();
        connect(updates, &UpdateService::updateAvailable, this,
            [this](const UpdateService::UpdateInfo& info) { onUpdateAvailable(info.version, info.releaseNotes); });
        connect(updates, &UpdateService::downloadProgressChanged, this, &MainWindow::onUpdateDownloadProgress);
        connect(updates, &UpdateService::updateReady, this, &MainWindow::onUpdateReady);
        connect(updates, &UpdateService::errorOccurred, this, &MainWindow::onUpdateError);
    }

    // Download progress mirrored into the details panel if it is showing that
    // torrent.
    if (app_->downloads()) {
        auto* downloads = app_->downloads();
        connect(downloads, &rats::service::DownloadService::progressUpdated, this,
            [this](const QString& hash, const QJsonObject& progress) {
                if (detailsPanel && detailsPanel->currentHash() == hash) {
                    qint64 downloaded = progress["downloaded"].toVariant().toLongLong();
                    // progressJson emits the full size under "total" (there is no
                    // "size" key) — reading "size" always yielded 0, so the panel
                    // showed "90 MB / 0" while downloading.
                    qint64 total = progress["total"].toVariant().toLongLong();
                    double progressVal = progress["progress"].toDouble();
                    int speed = static_cast<int>(progress["downloadSpeed"].toDouble());
                    detailsPanel->setDownloadProgress(progressVal, downloaded, total, speed);
                }
            });
        connect(downloads, &rats::service::DownloadService::downloadCompleted, this, [this](const QString& hash) {
            if (detailsPanel && detailsPanel->currentHash() == hash)
                detailsPanel->setDownloadCompleted();
        });
        connect(downloads, &rats::service::DownloadService::torrentRemoved, this, [this](const QString& hash) {
            if (detailsPanel && detailsPanel->currentHash() == hash)
                detailsPanel->resetDownloadState();
        });
    }

    // Torrent export: fetch runs in the service; here we drive the save dialog,
    // surface failures, and mirror progress into the status bar.
    if (app_->exporter()) {
        auto* exporter = app_->exporter();
        connect(exporter, &rats::service::TorrentExporter::exportReady, this, &MainWindow::onExportReady);
        connect(exporter, &rats::service::TorrentExporter::exportFailed, this,
            [this](const QString& hash, const QString& reason) {
                const bool visible = canFinishTorrentExport(hash);
                protectedExports_.remove(hash);
                if (visible)
                    QMessageBox::warning(this, tr("Export Torrent"), tr("Could not export the torrent.\n\n%1").arg(reason));
            });
        connect(exporter, &rats::service::TorrentExporter::statusMessage, this,
            [this](const QString& message, int timeoutMs) { showStatusMessage(message, timeoutMs); });
    }

    // Whole-database export/import/peer transfer. The service does the work on a
    // worker thread and reports the same JSON payload the REST API pushes; here
    // it becomes a status-bar line and a final message box.
    //
    // Only the *local* lane may interrupt: syncFinished belongs to the operation
    // this user started. Serving another peer reports through serveProgress /
    // serveFinished and stays in the status bar — a peer that gave up on our
    // upload is not this user's problem, and putting that in a modal dialog is
    // what the "database sync did not finish" reports were about.
    if (app_->databaseSync()) {
        auto* sync = app_->databaseSync();
        connect(sync, &rats::service::DatabaseSyncService::syncProgress, this,
            [this](const QJsonObject& info) { showStatusMessage(databaseSyncStatusText(info), 0); });
        connect(sync, &rats::service::DatabaseSyncService::statusMessage, this,
            [this](const QString& message, int timeoutMs) { showStatusMessage(message, timeoutMs); });
        connect(sync, &rats::service::DatabaseSyncService::serveProgress, this, [this](const QJsonObject& info) {
            const QString text = databaseServeStatusText(info);
            if (!text.isEmpty())
                showStatusMessage(text, 0);
        });
        connect(sync, &rats::service::DatabaseSyncService::serveFinished, this,
            [](const QString& peerId, bool success, const QJsonObject& summary) {
                // Deliberately log-only. See the note above.
                qInfo() << "[MainWindow] database serve to" << peerId.left(8) << (success ? "completed" : "ended:")
                        << summary["reason"].toString();
            });
        connect(sync, &rats::service::DatabaseSyncService::syncFinished, this,
            [this](bool success, const QJsonObject& summary) {
                if (!success) {
                    showStatusMessage(tr("Database sync failed."), 5000);
                    QMessageBox::warning(this, tr("Database Sync"),
                        tr("The database sync did not finish.\n\n%1").arg(summary["error"].toString()));
                    return;
                }

                const QString operation = summary["operation"].toString();
                const qint64 processed = summary["processed"].toVariant().toLongLong();
                if (operation == QLatin1String("export")) {
                    showStatusMessage(tr("Exported %n torrent(s).", nullptr, static_cast<int>(processed)), 8000);
                    QMessageBox::information(this, tr("Export Database"),
                        tr("Exported %n torrent(s) to:\n%1", nullptr, static_cast<int>(processed))
                            .arg(summary["path"].toString()));
                    return;
                }
                const qint64 inserted = summary["inserted"].toVariant().toLongLong();
                const qint64 merged = summary["merged"].toVariant().toLongLong();
                showStatusMessage(
                    tr("Imported %n new torrent(s) (%1 already known).", nullptr, static_cast<int>(inserted))
                        .arg(merged),
                    8000);
                QMessageBox::information(this, tr("Import Database"),
                    tr("Merge finished.\n\n%1 new torrents added\n%2 already in your index").arg(inserted).arg(merged));
            });
    }

    // Background data migrations run (in a worker thread) while the window is up
    // — surface their progress in the status bar and report failures. Sync
    // pre-start migrations finish before this window exists (see
    // Application::start()).
    if (app_->migrations()) {
        auto* migrations = app_->migrations();
        connect(
            migrations, &rats::service::MigrationService::migrationProgress, this, &MainWindow::onMigrationProgress);
        connect(migrations, &rats::service::MigrationService::migrationError, this,
            [this](const QString& migrationId, const QString& error) {
                QMessageBox::warning(this, tr("Data Migration"),
                    tr("A background data migration failed; it "
                       "will retry on the next start.\n\n%1: %2")
                        .arg(migrationId, error));
            });
        connect(migrations, &rats::service::MigrationService::allMigrationsCompleted, this,
            [this]() { showStatusMessage(tr("Data migration complete"), 4000); });
    }
}

void MainWindow::connectPeerSignals()
{
    if (!app_->peerApi())
        return;
    auto* peerApi = app_->peerApi();

    const auto queueResults = [this](const QString& searchId, const QJsonArray& torrents) {
        if (searchId.isEmpty() || searchId != currentSearchId_)
            return;
        for (const auto& value : torrents) {
            auto hit = codec::searchHitFromJson(value.toObject());
            if (torrentVisibleForSearch(hit.torrent))
                pendingRemoteResults_.append(std::move(hit));
        }
        if (!pendingRemoteResults_.isEmpty() && !remoteResultsTimer_->isActive())
            remoteResultsTimer_->start();
    };
    connect(peerApi, &rats::peer::PeerApi::remoteSearchResults, this, queueResults);
    connect(peerApi, &rats::peer::PeerApi::remoteFileSearchResults, this, queueResults);
}

// --- Search filters (size / file-count ranges) ------------------------------

namespace {
// Unit multipliers offered next to each size field. The combo carries the
// multiplier as its item data, so reading a field back is one multiplication.
void fillSizeUnits(QComboBox* combo, int defaultIndex)
{
    combo->addItem(QObject::tr("KB"), QVariant::fromValue<qint64>(1024LL));
    combo->addItem(QObject::tr("MB"), QVariant::fromValue<qint64>(1024LL * 1024));
    combo->addItem(QObject::tr("GB"), QVariant::fromValue<qint64>(1024LL * 1024 * 1024));
    combo->addItem(QObject::tr("TB"), QVariant::fromValue<qint64>(1024LL * 1024 * 1024 * 1024));
    combo->setCurrentIndex(defaultIndex);
}

qint64 sizeFieldBytes(const QDoubleSpinBox* spin, const QComboBox* unit)
{
    if (spin->value() <= 0.0)
        return 0; // "any"
    return static_cast<qint64>(spin->value() * static_cast<double>(unit->currentData().toLongLong()));
}
} // namespace

void MainWindow::setupSearchFilters()
{
    filtersButton = new QToolButton(this);
    // Styled through the theme sheets to match the combo boxes it sits between;
    // the plain QToolButton rule is the flat toolbar look.
    filtersButton->setObjectName("searchFiltersButton");
    filtersButton->setPopupMode(QToolButton::InstantPopup);
    filtersButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    filtersButton->setMinimumHeight(44);
    filtersButton->setCursor(Qt::PointingHandCursor);

    // A drop-down rather than four more widgets in the search bar: the ranges
    // are used far less often than the type/sort combos, and the button label
    // still reports how many of them are active.
    filtersMenu = new QMenu(filtersButton);
    QWidget* panel = new QWidget(filtersMenu);
    QFormLayout* form = new QFormLayout(panel);
    form->setContentsMargins(12, 10, 12, 10);
    form->setSpacing(8);

    // Every field treats 0 as "no bound", which is what the special value text
    // spells out — an empty-looking spin box would read as "zero bytes".
    auto makeSizeRow = [panel](QDoubleSpinBox*& spin, QComboBox*& unit, int defaultUnitIndex) {
        spin = new QDoubleSpinBox(panel);
        spin->setRange(0.0, 999999.0);
        spin->setDecimals(2);
        spin->setSpecialValueText(tr("any"));
        spin->setMinimumWidth(110);
        unit = new QComboBox(panel);
        unit->setObjectName("searchFilterUnit"); // narrower than the global combo min-width
        fillSizeUnits(unit, defaultUnitIndex);

        QWidget* row = new QWidget(panel);
        QHBoxLayout* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(6);
        layout->addWidget(spin, 1);
        layout->addWidget(unit);
        return row;
    };

    form->addRow(tr("Size from:"), makeSizeRow(sizeMinSpin, sizeMinUnit, 1)); // MB
    form->addRow(tr("Size to:"), makeSizeRow(sizeMaxSpin, sizeMaxUnit, 2)); // GB

    auto makeCountSpin = [panel](QSpinBox*& spin) {
        spin = new QSpinBox(panel);
        spin->setRange(0, 1000000);
        spin->setSpecialValueText(tr("any"));
        spin->setMinimumWidth(110);
        return spin;
    };
    form->addRow(tr("Files from:"), makeCountSpin(filesMinSpin));
    form->addRow(tr("Files to:"), makeCountSpin(filesMaxSpin));

    QPushButton* resetButton = new QPushButton(tr("Reset filters"), panel);
    // Neutral: the popup has no accept button, so nothing here should read as
    // the primary action.
    resetButton->setObjectName("secondaryButton");
    resetButton->setCursor(Qt::PointingHandCursor);
    form->addRow(resetButton);

    QWidgetAction* panelAction = new QWidgetAction(filtersMenu);
    panelAction->setDefaultWidget(panel);
    filtersMenu->addAction(panelAction);
    filtersButton->setMenu(filtersMenu);

    connect(resetButton, &QPushButton::clicked, this, &MainWindow::resetSearchFilters);
    // The label has to stay truthful while the popup is open, so every editor
    // feeds it; the search itself only re-runs once the popup closes.
    connect(sizeMinSpin, &QDoubleSpinBox::valueChanged, this, &MainWindow::updateSearchFiltersButton);
    connect(sizeMaxSpin, &QDoubleSpinBox::valueChanged, this, &MainWindow::updateSearchFiltersButton);
    connect(filesMinSpin, &QSpinBox::valueChanged, this, &MainWindow::updateSearchFiltersButton);
    connect(filesMaxSpin, &QSpinBox::valueChanged, this, &MainWindow::updateSearchFiltersButton);
    connect(sizeMinUnit, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
        [this](int) { updateSearchFiltersButton(); });
    connect(sizeMaxUnit, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
        [this](int) { updateSearchFiltersButton(); });

    updateSearchFiltersButton();
}

MainWindow::SearchFilters MainWindow::currentSearchFilters() const
{
    SearchFilters filters;
    if (!sizeMinSpin)
        return filters;
    filters.sizeMin = sizeFieldBytes(sizeMinSpin, sizeMinUnit);
    filters.sizeMax = sizeFieldBytes(sizeMaxSpin, sizeMaxUnit);
    filters.filesMin = filesMinSpin->value();
    filters.filesMax = filesMaxSpin->value();
    return filters;
}

void MainWindow::updateSearchFiltersButton()
{
    if (!filtersButton)
        return;

    // An upper bound below the lower one can only ever return nothing, so the
    // one the user is not editing follows along instead of silently emptying
    // the result list. Raising the max to the min settles on the second pass.
    const SearchFilters filters = currentSearchFilters();
    if (filters.sizeMin > 0 && filters.sizeMax > 0 && filters.sizeMax < filters.sizeMin) {
        const qint64 unit = sizeMaxUnit->currentData().toLongLong();
        QSignalBlocker block(sizeMaxSpin);
        sizeMaxSpin->setValue(static_cast<double>(filters.sizeMin) / static_cast<double>(unit));
    }
    if (filters.filesMin > 0 && filters.filesMax > 0 && filters.filesMax < filters.filesMin) {
        QSignalBlocker block(filesMaxSpin);
        filesMaxSpin->setValue(filters.filesMin);
    }

    const SearchFilters settled = currentSearchFilters();
    const int active = settled.activeCount();
    filtersButton->setText(active > 0 ? tr("Filters (%1)").arg(active) : tr("Filters"));

    QStringList parts;
    if (settled.sizeMin > 0)
        parts << tr("size from %1").arg(rats::ui::formatSize(settled.sizeMin));
    if (settled.sizeMax > 0)
        parts << tr("size to %1").arg(rats::ui::formatSize(settled.sizeMax));
    if (settled.filesMin > 0)
        parts << tr("from %n file(s)", nullptr, settled.filesMin);
    if (settled.filesMax > 0)
        parts << tr("to %n file(s)", nullptr, settled.filesMax);
    filtersButton->setToolTip(
        parts.isEmpty() ? tr("Filter results by size and file count") : parts.join(QLatin1String(", ")));
}

void MainWindow::resetSearchFilters()
{
    if (!sizeMinSpin)
        return;
    sizeMinSpin->setValue(0.0);
    sizeMaxSpin->setValue(0.0);
    filesMinSpin->setValue(0);
    filesMaxSpin->setValue(0);
}

void MainWindow::syncDesktopAdultContent()
{
    const auto* config = app_ ? app_->config() : nullptr;
    const auto mode = config ? config->desktopAdultMode() : AdultContentMode::Hide;
    const bool unlocked = config && config->desktopAdultModesUnlocked();
    const QSignalBlocker blocker(adultModeCombo_);
    adultModeCombo_->setCurrentIndex(adultModeCombo_->findData(static_cast<int>(mode)));
    adultModeCombo_->setVisible(unlocked);
    adultModeUnlock_->setEnabled(config && !unlocked);
    if (adultMode_ == mode)
        return;
    adultMode_ = mode;
    libraryWidget_->setAdultContentMode(mode);
    if (!currentSearchQuery_.isEmpty())
        performSearch(currentSearchQuery_, false);
}

void MainWindow::performSearch(const QString& query, bool foreground)
{
    if (query.trimmed().isEmpty())
        return;
    if (const QString error = SearchService::queryError(query); !error.isEmpty()) {
        showStatusMessage(error, 5000);
        return;
    }

    currentSearchQuery_ = query;
    const QString searchId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    currentSearchId_ = searchId;
    remoteResultsTimer_->stop();
    pendingRemoteResults_.clear();
    const QString dhtHash = SearchService::extractInfoHash(query);
    // Remember what the user searched for (a no-op while history is disabled).
    if (foreground && app_->searchHistory())
        app_->searchHistory()->add(query);
    qInfo() << "Search started:" << query.left(50) << (query.length() > 50 ? "..." : "");
    showStatusMessage(tr("🔍 Searching..."), 2000);

    if (foreground)
        tabWidget->setCurrentIndex(0); // switch to Search Results

    // Map the sort combo selection onto the request.
    const QString sortData = sortComboBox->currentData().toString();
    QString sort = "seeders";
    if (sortData.startsWith("seeders"))
        sort = "seeders";
    else if (sortData.startsWith("size"))
        sort = "size";
    else if (sortData.startsWith("added"))
        sort = "added";
    else if (sortData.startsWith("name"))
        sort = "name";

    SearchService::Request req;
    req.query = query;
    req.limit = 50;
    req.sort = sort;
    req.descending = sortData.endsWith("desc");
    req.adultMode = adultMode_;
    req.fuzzy = fuzzySearchCheckBox->isChecked();
    req.contentType = typeComboBox->currentData().toString();

    const SearchFilters filters = currentSearchFilters();
    req.sizeMin = filters.sizeMin;
    req.sizeMax = filters.sizeMax;
    req.filesMin = filters.filesMin;
    req.filesMax = filters.filesMax;

    searchResultModel->clearResults();
    if (tabWidget->currentWidget() == resultsTableView->parentWidget())
        onDetailsPanelCloseRequested();
    if (app_->peerApi())
        app_->peerApi()->requestSearch(dhtHash.isEmpty() ? searchId : QString(), req);

    const auto mode = dhtHash.isEmpty() ? SearchService::Mode::Both : SearchService::Mode::Torrents;
    if (!app_->search()->searchAsync(this, req, mode, SearchService::Lane::Desktop,
            [this, searchId, dhtHash, req](SearchService::Results found) {
                if (currentSearchId_ != searchId)
                    return;
                found.torrents.append(std::move(found.files));
                searchResultModel->addResults(found.torrents);
                showStatusMessage(tr("✅ Found %n torrent(s)", nullptr, searchResultsFilter_->rowCount()), 3000);
                if (!found.hashMayFetch)
                    return;
                if (app_->peerApi())
                    app_->peerApi()->requestSearch(searchId, req);
                if (!app_->api())
                    return;
                QPointer<MainWindow> self(this);
                app_->api()->call("torrent.get", { { "hash", dhtHash }, { "files", true },
                    { "adultMode", rats::domain::adultContentModeKey(req.adultMode) } },
                    [self, searchId, req](const Result& result) {
                        if (!self || !result.ok() || self->currentSearchId_ != searchId)
                            return;
                        SearchHit hit;
                        hit.torrent = codec::torrentFromJson(result.data().toObject());
                        if (self->torrentVisibleForSearch(hit.torrent) && SearchService::matchesFilters(req, hit.torrent)) {
                            self->searchResultModel->addResult(hit);
                            self->showStatusMessage(tr("✅ Found torrent via DHT"), 3000);
                        }
                    });
            }))
        showStatusMessage(tr("Search is busy. Try again."), 3000);
}

void MainWindow::updateStatusBar()
{
    if (cachedRemoteTorrentCount_ > 0) {
        torrentCountLabel->setText(tr("📦 Torrents: %1 + %2").arg(cachedTorrentCount_).arg(cachedRemoteTorrentCount_));
    } else {
        torrentCountLabel->setText(tr("📦 Torrents: %1").arg(cachedTorrentCount_));
    }
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    rats::app::ConfigStore* config = app_ ? app_->config() : nullptr;

    // An update install is deliberately shutting the app down. Never intercept
    // it with the tray or a confirmation prompt — the external updater is
    // blocked waiting for this process to exit.
    if (updateInstalling_) {
        saveSettings();
        event->accept();
        QApplication::quit();
        return;
    }

    // Hide to tray instead of closing if enabled.
    bool closeToTray = config ? config->trayOnClose() : false;
    if (closeToTray && trayIcon && trayIcon->isVisible()) {
        hide();
        if (!trayNotificationShown_) {
            trayIcon->showMessage(tr("Rats Search Adv"), tr("Application is still running in the system tray."),
                QSystemTrayIcon::Information, 2000);
            trayNotificationShown_ = true;
        }
        event->ignore();
        return;
    }

    // Confirm exit, unless the user switched the prompt off (here via "Don't ask
    // again", or in Settings).
    if (!config || config->confirmExit()) {
        QMessageBox box(QMessageBox::Question, tr("Confirm Exit"), tr("Are you sure you want to exit Rats Search Adv?"),
            QMessageBox::Yes | QMessageBox::No, this);
        box.setDefaultButton(QMessageBox::Yes);
        QCheckBox* dontAsk = new QCheckBox(tr("Don't ask again"), &box);
        box.setCheckBox(dontAsk);
        if (box.exec() != QMessageBox::Yes) {
            event->ignore();
            return;
        }
        if (config && dontAsk->isChecked())
            config->setConfirmExit(false);
    }

    // Persist UI state; service shutdown (DB, P2P, session) is
    // main()/Application's job.
    saveSettings();
    event->accept();

    if (isHidden())
        QApplication::quit();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    if (event->mimeData()->hasUrls()) {
        for (const QUrl& url : event->mimeData()->urls()) {
            if (url.isLocalFile() && (url.toLocalFile().endsWith(".torrent", Qt::CaseInsensitive)
                    || QFileInfo(url.toLocalFile()).isDir())) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    event->ignore();
}

void MainWindow::dropEvent(QDropEvent* event)
{
    if (!event->mimeData()->hasUrls()) {
        event->ignore();
        return;
    }

    QStringList paths;
    bool includesDirectory = false;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (!url.isLocalFile())
            continue;
        const QString path = url.toLocalFile();
        const bool directory = QFileInfo(path).isDir();
        if (directory || path.endsWith(".torrent", Qt::CaseInsensitive))
            paths.append(path);
        includesDirectory |= directory;
    }

    if (paths.isEmpty() || showRunningTorrentImport()) {
        event->ignore();
        return;
    }

    event->acceptProposedAction();

    showTorrentFileImport(std::move(paths), includesDirectory);
}

// ============================================================================
// Search / selection slots
// ============================================================================

void MainWindow::onSearchButtonClicked()
{
    performSearch(searchLineEdit->text());
}

void MainWindow::onSearchTextChanged(const QString& text)
{
    searchButton->setEnabled(!text.isEmpty());
}

// ============================================================================
// Search history
// ============================================================================

void MainWindow::setupSearchHistory()
{
    searchHistoryModel = new QStringListModel(this);
    searchCompleter = new QCompleter(searchHistoryModel, this);
    searchCompleter->setCaseSensitivity(Qt::CaseInsensitive);
    // Substring matching, so "ubuntu 24" also surfaces "xubuntu 24.04"; with an
    // empty prefix every entry matches, which is what the click-to-drop-down
    // path below relies on.
    searchCompleter->setFilterMode(Qt::MatchContains);
    searchCompleter->setCompletionMode(QCompleter::PopupCompletion);
    searchCompleter->setMaxVisibleItems(12);
    searchLineEdit->setCompleter(searchCompleter);

    // Picking an entry from the dropdown runs it immediately — activated fires
    // after the line edit has been filled in.
    connect(searchCompleter, QOverload<const QString&>::of(&QCompleter::activated), this,
        [this](const QString& text) { performSearch(text); });

    // Focus/click on an empty field drops down the whole history.
    searchLineEdit->installEventFilter(this);

    // The history lives next to the standard cut/copy/paste menu.
    searchLineEdit->setContextMenuPolicy(Qt::CustomContextMenu);

    refreshSearchHistory();
}

void MainWindow::refreshSearchHistory()
{
    if (!searchHistoryModel || !app_ || !app_->searchHistory())
        return;
    searchHistoryModel->setStringList(app_->searchHistory()->queries());
}

void MainWindow::showSearchHistoryPopup()
{
    if (!searchCompleter || !searchLineEdit->hasFocus() || !searchLineEdit->text().isEmpty()
        || searchHistoryModel->rowCount() == 0)
        return;
    searchCompleter->setCompletionPrefix(QString());
    searchCompleter->complete();
}

void MainWindow::showSearchContextMenu(const QPoint& pos)
{
    // Start from the built-in menu so cut/copy/paste/undo stay available.
    QMenu* menu = searchLineEdit->createStandardContextMenu();
    menu->setAttribute(Qt::WA_DeleteOnClose);

    const QStringList history = app_ && app_->searchHistory() ? app_->searchHistory()->queries(10) : QStringList();
    if (!history.isEmpty()) {
        menu->addSeparator();
        QMenu* recent = menu->addMenu(tr("🕘 Recent searches"));
        for (const QString& query : history) {
            QAction* action = recent->addAction(query);
            connect(action, &QAction::triggered, this, [this, query]() {
                searchLineEdit->setText(query);
                performSearch(query);
            });
        }
        recent->addSeparator();
        recent->addAction(tr("Clear search history"), this, &MainWindow::clearSearchHistory);
    }

    menu->popup(searchLineEdit->mapToGlobal(pos));
}

void MainWindow::clearSearchHistory()
{
    if (app_ && app_->searchHistory() && app_->searchHistory()->clear())
        showStatusMessage(tr("🕘 Search history cleared"), 3000);
}

void MainWindow::onTorrentSelected(const QModelIndex& index)
{
    if (!index.isValid()) {
        if (tabWidget->currentWidget() == resultsTableView->parentWidget()
            && !resultsTableView->selectionModel()->hasSelection())
            onDetailsPanelCloseRequested();
        return;
    }
    const SearchHit hit = searchResultModel->getHit(searchResultsFilter_->mapToSource(index).row());
    if (!hit.torrent.isValid())
        return;

    showTorrentDetails(hit.torrent, hit.sourcePeerId);
}

void MainWindow::onTorrentDoubleClicked(const QModelIndex& index)
{
    if (!index.isValid())
        return;
    Torrent torrent = searchResultModel->getTorrent(searchResultsFilter_->mapToSource(index).row());
    if (torrent.isValid())
        openMagnetLink(torrent);
}

void MainWindow::onSortOrderChanged(int index)
{
    Q_UNUSED(index);
    if (!currentSearchQuery_.isEmpty())
        performSearch(currentSearchQuery_);
}

void MainWindow::onTabChanged(int index)
{
    Q_UNUSED(index);

    QWidget* currentWidget = tabWidget->currentWidget();
    if (!currentWidget)
        return;

    Torrent selectedTorrent;
    QString selectedPeer;

    if (currentWidget == resultsTableView->parentWidget()) {
        const auto idx = searchResultsFilter_->mapToSource(resultsTableView->currentIndex());
        if (idx.isValid()) {
            const auto hit = searchResultModel->getHit(idx.row());
            selectedTorrent = hit.torrent;
            selectedPeer = hit.sourcePeerId;
        }
    } else if (currentWidget == downloadsWidget) {
        // Downloads tab has no torrent selection — hide the detail panels.
        detailsPanel->hide();
        filesWidget->clear();
        filesWidget->hide();
        return;
    } else {
        // Any of the torrent-table / activity tabs: restore its remembered
        // selection.
        selectedTorrent = tabSelection_.value(currentWidget);
    }

    if (selectedTorrent.isValid()) {
        showTorrentDetails(selectedTorrent, selectedPeer);
    } else {
        detailsPanel->hide();
        filesWidget->clear();
        filesWidget->hide();
    }
}

void MainWindow::onDetailsPanelCloseRequested()
{
    ++filesRequestId_;
    if (app_ && app_->search())
        app_->search()->cancelDetails();
    detailsPanel->hide();
    detailsPanel->clear();
    filesWidget->clear();
    filesWidget->hide();
    resultsTableView->clearSelection();
}

bool MainWindow::isFilteredTorrentView() const
{
    return tabWidget->currentWidget() == libraryWidget_ || tabWidget->currentWidget() == resultsTableView->parentWidget();
}

bool MainWindow::torrentVisibleForSearch(const Torrent& torrent) const
{
    return torrent.isValid() && !app_->torrents()->isExcluded(torrent.hash)
        && rats::domain::allowsAdultContentMode(adultMode_, torrent.contentCategory);
}

void MainWindow::showTorrentDetails(const Torrent& torrent, const QString& peerId)
{
    if (app_ && app_->torrents()->isExcluded(torrent.hash))
        return;
    const bool filterDetails = isFilteredTorrentView();
    if (filterDetails && !torrentVisibleForSearch(torrent)) {
        onDetailsPanelCloseRequested();
        return;
    }
    const quint64 requestId = ++filesRequestId_;
    auto* search = app_ ? app_->search() : nullptr;
    if (search)
        search->cancelDetails();
    const auto mode = filterDetails ? adultMode_ : AdultContentMode::All;
    detailsPanel->setTorrent(torrent, mode);
    detailsPanel->show();

    filesWidget->setTorrent(torrent);
    filesWidget->show();
    verticalSplitter->setSizes(filesSplitterSizes_);
    if (filesWidget->hasCompleteFiles(torrent.files) || !search || !app_->api())
        return;

    filesWidget->setStatus(tr("Loading complete file list..."));
    QPointer<MainWindow> self(this);
    const auto current = [self, requestId, hash = torrent.hash] {
        return self && self->filesRequestId_ == requestId && self->detailsPanel->isVisible()
            && self->detailsPanel->currentHash() == hash;
    };
    const auto unavailable = [self] {
        self->filesWidget->setStatus(self->tr("Complete file list unavailable; select the torrent to retry."));
    };
    const auto showFiles = [self, hash = torrent.hash, expected = torrent.files, filterDetails](const Torrent& fetched) {
        if (filterDetails && fetched.isValid() && !self->torrentVisibleForSearch(fetched)) {
            self->onDetailsPanelCloseRequested();
            return true;
        }
        if (!fetched.fileList.isEmpty() && fetched.hash == hash) {
            self->filesWidget->setFiles(hash, fetched.name, fetched.fileList);
            return self->filesWidget->hasCompleteFiles(qMax(expected, fetched.files));
        }
        return false;
    };
    const auto remote = [self, current, showFiles, unavailable, hash = torrent.hash, peerId, mode] {
        self->app_->api()->call("torrent.get",
            QJsonObject{{"hash", hash}, {"files", true}, {"peer", peerId}, {"adultMode", rats::domain::adultContentModeKey(mode)}},
            [current, showFiles, unavailable](const Result& result) {
                if (current() && (!result.ok() || !showFiles(codec::torrentFromJson(result.data().toObject()))))
                    unavailable();
            });
    };
    if (!search->getAsync(this, torrent.hash, true, SearchService::Lane::Details, mode,
            [current, showFiles, remote, unavailable](SearchService::LookupResult local) {
                if (!current() || (local.torrent && showFiles(*local.torrent)))
                    return;
                if (local.mayFetch)
                    remote();
                else
                    unavailable();
            }))
        unavailable();
}

void MainWindow::openMagnetLink(const Torrent& torrent)
{
    if (app_ && (app_->torrents()->isExcluded(torrent.hash) || (isFilteredTorrentView() && !torrentVisibleForSearch(torrent))))
        return;
    QDesktopServices::openUrl(QUrl(torrent.magnetLink()));
}

QVector<Torrent> MainWindow::selectedSearchTorrents() const
{
    QVector<Torrent> torrents;
    for (const auto& index : resultsTableView->selectionModel()->selectedRows()) {
        auto torrent = searchResultModel->getTorrent(searchResultsFilter_->mapToSource(index).row());
        if (torrentVisibleForSearch(torrent))
            torrents.append(std::move(torrent));
    }
    return torrents;
}

void MainWindow::addSelectedSearchFavorites()
{
    auto* favorites = app_->favorites();
    auto torrents = selectedSearchTorrents();
    if (!favorites || torrents.isEmpty())
        return;
    torrents.removeIf([&](const Torrent& torrent) { return favorites->isFavorite(torrent.hash); });
    if (torrents.isEmpty()) {
        showStatusMessage(tr("The selected torrents are already in Favorites."), 3000);
        return;
    }
    const auto folder = FavoritesWidget::chooseFolder(this, favorites->folders(), tr("Add to Favorites"));
    if (!folder)
        return;
    const auto added = favorites->addMany(torrents, *folder);
    if (added > 0)
        showStatusMessage(tr("Added %n torrent(s) to Favorites", nullptr, static_cast<int>(added)), 3000);
}

void MainWindow::onDownloadRequested(const QString& hash)
{
    qInfo() << "Download requested for torrent:" << hash.left(16);

    QMenu menu(this);
    menu.setStyleSheet(this->styleSheet());

    QString defaultPath = app_->config() ? app_->config()->downloadPath() : QString();

    QString defaultText = tr("📥 Download to default folder");
    if (!defaultPath.isEmpty()) {
        QString shortPath = defaultPath;
        if (shortPath.length() > 40)
            shortPath = "..." + shortPath.right(37);
        defaultText = tr("📥 Download to: %1").arg(shortPath);
    }
    QAction* defaultAction = menu.addAction(defaultText);
    defaultAction->setToolTip(defaultPath);

    QAction* customAction = menu.addAction(tr("📂 Choose download location..."));
    menu.addSeparator();
    QAction* cancelAction = menu.addAction(tr("❌ Cancel"));

    QAction* selectedAction = menu.exec(QCursor::pos());
    if (selectedAction == cancelAction || selectedAction == nullptr)
        return;

    QString downloadPath;
    if (selectedAction == defaultAction) {
        downloadPath = defaultPath;
    } else if (selectedAction == customAction) {
        QString startDir
            = defaultPath.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) : defaultPath;
        downloadPath = QFileDialog::getExistingDirectory(this, tr("Select Download Location"), startDir);
        if (downloadPath.isEmpty())
            return;
    }

    if (app_->downloads()) {
        qInfo() << "Starting download:" << hash.left(16) << "to:" << downloadPath;
        bool ok = app_->downloads()->add(hash, downloadPath);
        if (ok) {
            showStatusMessage(tr("⬇️ Download started"), 2000);
            if (detailsPanel && detailsPanel->currentHash() == hash)
                detailsPanel->setDownloadProgress(0.0, 0, 0, 0);
        } else {
            QMessageBox::warning(this, tr("Download Failed"),
                tr("Could not start the download. Check the info "
                   "hash and try again."));
        }
    }
}

void MainWindow::showTorrentContextMenu(const QPoint& pos)
{
    QModelIndex index = resultsTableView->indexAt(pos);
    if (!index.isValid())
        return;

    const auto hit = searchResultModel->getHit(searchResultsFilter_->mapToSource(index).row());
    const Torrent& torrent = hit.torrent;
    if (!torrentVisibleForSearch(torrent))
        return;

    auto* selection = resultsTableView->selectionModel();
    if (!selection->isSelected(index))
        selection->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QMenu contextMenu(this);
    connect(app_->config(), &rats::app::ConfigStore::configChanged, &contextMenu, [&contextMenu](const QStringList& keys) {
        if (keys.contains(QStringLiteral("desktopAdultMode")))
            contextMenu.close();
    });
    rats::ui::addTorrentActions(
        &contextMenu, this, torrent, [this](const QString& message) { showStatusMessage(message, 2000); },
        [this, torrent] { return torrentVisibleForSearch(torrent); });

    contextMenu.addSeparator();

    contextMenu.addAction(tr("Exclude selected torrents..."), this, [this] {
        QStringList hashes;
        for (const auto& torrent : selectedSearchTorrents())
            hashes.append(torrent.hash);
        TorrentLibraryWidget::confirmExclusion(this, app_->torrents(), hashes);
    });

    // Favorites.
    if (app_->favorites()) {
        const auto selected = resultsTableView->selectionModel();
        if (!selected->isSelected(index))
            selected->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        if (selected->selectedRows().size() > 1) {
            contextMenu.addAction(tr("Add selected to Favorites"), this, &MainWindow::addSelectedSearchFavorites);
        } else if (app_->favorites()->isFavorite(torrent.hash)) {
            QAction* removeFavAction = contextMenu.addAction(tr("★ Remove from Favorites"));
            connect(removeFavAction, &QAction::triggered, [this, torrent]() {
                if (torrentVisibleForSearch(torrent) && app_->favorites()->remove(torrent.hash))
                    showStatusMessage(tr("Removed from favorites"), 2000);
            });
        } else {
            QAction* addFavAction = contextMenu.addAction(tr("⭐ Add to Favorites"));
            connect(addFavAction, &QAction::triggered, this, &MainWindow::addSelectedSearchFavorites);
        }
    }

    contextMenu.addSeparator();

    QAction* exportAction = contextMenu.addAction(tr("💾 Export to .torrent file..."));
    connect(exportAction, &QAction::triggered, [this, torrent]() { exportTorrentToFile(torrent); });

    QAction* detailsAction = contextMenu.addAction(tr("Show Details"));
    connect(detailsAction, &QAction::triggered, this, [this, hit]() {
        showTorrentDetails(hit.torrent, hit.sourcePeerId);
    });

    contextMenu.exec(resultsTableView->viewport()->mapToGlobal(pos));
}

void MainWindow::exportTorrentToFile(const Torrent& torrent)
{
    if (app_ && (app_->torrents()->isExcluded(torrent.hash) || (isFilteredTorrentView() && !torrentVisibleForSearch(torrent))))
        return;
    if (!torrent.isValid())
        return;
    if (!app_->exporter()) {
        QMessageBox::warning(this, tr("Export Torrent"), tr("Export is not available in this build."));
        return;
    }
    // Async: TorrentExporter fetches metadata (BEP 9) if needed, caches the
    // .torrent, then fires exportReady → onExportReady prompts for a save path.
    if (isFilteredTorrentView())
        protectedExports_.insert(torrent.hash, torrent);
    else
        protectedExports_.remove(torrent.hash);
    app_->exporter()->requestExport(torrent.hash, torrent.name);
}

bool MainWindow::canFinishTorrentExport(const QString& hash) const
{
    const auto pending = protectedExports_.constFind(hash);
    return !app_->torrents()->isExcluded(hash)
        && (pending == protectedExports_.cend() || torrentVisibleForSearch(*pending));
}

void MainWindow::onExportReady(const QString& hash, const QString& name, const QString& cachePath)
{
    const bool visible = canFinishTorrentExport(hash);
    protectedExports_.remove(hash);
    if (!visible)
        return;
    // Build a readable default filename from the torrent name.
    QString suggested = name.trimmed();
    static const QRegularExpression illegal(R"([<>:"/\\|?*\x00-\x1f])");
    suggested.replace(illegal, QStringLiteral("_"));
    if (suggested.isEmpty())
        suggested = hash;
    if (suggested.length() > 200)
        suggested.truncate(200);
    const QString defaultPath = QDir(QDir::homePath()).absoluteFilePath(suggested + QStringLiteral(".torrent"));

    QString destination = QFileDialog::getSaveFileName(
        this, tr("Export Torrent As"), defaultPath, tr("Torrent Files (*.torrent);;All Files (*)"));
    if (destination.isEmpty())
        return; // user cancelled
    if (!destination.endsWith(QStringLiteral(".torrent"), Qt::CaseInsensitive))
        destination += QStringLiteral(".torrent");

    if (QFile::exists(destination))
        QFile::remove(destination);
    if (!QFile::copy(cachePath, destination)) {
        QMessageBox::critical(this, tr("Export Torrent"), tr("Failed to save torrent to:\n%1").arg(destination));
        return;
    }
    showStatusMessage(tr("Torrent exported to %1").arg(destination), 4000);
}

void MainWindow::onMigrationProgress(const QString& migrationId, qint64 current, qint64 total)
{
    Q_UNUSED(migrationId);
    // Pull the human-readable description from the service (thread-safe).
    const auto progress = app_->migrations()->currentProgress();
    const QString what = progress.description.isEmpty() ? tr("Migrating data") : progress.description;
    // Shown in the dedicated message slot; the peer/DHT/torrent counters are
    // unaffected. 0 = persist until the next progress tick / completion.
    if (total > 0) {
        const int percent = static_cast<int>((current * 100) / total);
        showStatusMessage(tr("%1: %2 / %3 (%4%)").arg(what).arg(current).arg(total).arg(percent), 0);
    } else {
        showStatusMessage(tr("%1…").arg(what), 0);
    }
}

// ============================================================================
// Network status
// ============================================================================

void MainWindow::onPeerCountChanged(int count)
{
    peerCountLabel->setText(tr("👥 Peers: %1").arg(count));
    refreshP2PStatus();
}

void MainWindow::refreshP2PStatus()
{
    auto* transport = app_ ? app_->transport() : nullptr;
    if (!transport || !transport->isRunning()) {
        p2pState_ = P2PState::NotStarted;
    } else if (transport->peerCount() > 0) {
        p2pState_ = P2PState::Connected;
    } else {
        p2pState_ = P2PState::NoConnection;
    }
    paintP2PIndicator();
}

void MainWindow::refreshSpiderStatus()
{
    // Read the crawler's live state instead of latching onto its statusChanged
    // signal: Application::start() runs before MainWindow exists, so the initial
    // "Active" is emitted with nobody connected yet.
    auto* crawler = app_ ? app_->crawler() : nullptr;
    const bool running = crawler && crawler->isRunning();
    spiderStatusLabel->setToolTip(crawler
        ? tr("Metadata requests: %1 active; configured limit: %2%3")
            .arg(crawler->activeMetadataFetches()).arg(crawler->metadataConcurrency())
            .arg(crawler->metadataBackpressured() ? tr("; waiting for capacity") : QString())
        : QString());
    spiderStatusLabel->setText(tr("🕷️ Spider: %1").arg(running ? tr("Active") : tr("Stopped")));
}

void MainWindow::paintP2PIndicator()
{
    QString indicator;
    QString statusText;

    switch (p2pState_) {
    case P2PState::NotStarted:
        indicator = "<span style='color: #e74c3c; font-size: 14px;'>●</span>";
        statusText = tr("P2P: Not Started");
        break;
    case P2PState::NoConnection:
        indicator = "<span style='color: #f39c12; font-size: 14px;'>●</span>";
        statusText = tr("P2P: No Peers");
        break;
    case P2PState::Connected:
        indicator = "<span style='color: #27ae60; font-size: 14px;'>●</span>";
        statusText = tr("P2P: Connected");
        break;
    }

    p2pStatusLabel->setText(QString("%1 %2").arg(indicator, statusText));
}

void MainWindow::updateNetworkStatus()
{
    auto* transport = app_ ? app_->transport() : nullptr;
    if (transport && transport->isRunning()) {
        size_t dhtNodes = transport->dhtNodeCount();
        if (transport->isDhtRunning())
            dhtNodeCountLabel->setText(tr("🌐 DHT: %n node(s)", nullptr, static_cast<int>(dhtNodes)));
        else
            dhtNodeCountLabel->setText(tr("🌐 DHT: Offline"));
    } else if (p2pState_ != P2PState::NotStarted) {
        dhtNodeCountLabel->setText(tr("🌐 DHT: Offline"));
    }

    refreshSpiderStatus();
}

void MainWindow::onTorrentIndexed(const Torrent& torrent)
{
    if (app_->torrents()->isExcluded(torrent.hash))
        return;
    showStatusMessage(tr("📥 Indexed: %1").arg(torrent.name), 2000);
    // The torrent count follows the repository's statisticsChanged signal, and
    // tracker checks are driven by TrackerService (wired inside Application), so
    // nothing else to do here.
}

// ============================================================================
// Settings / theme / language
// ============================================================================

void MainWindow::onDarkModeChanged(bool enabled)
{
    qInfo() << "Theme changed to:" << (enabled ? "dark" : "light");
    applyTheme(enabled);
}

void MainWindow::showSettings()
{
    qInfo() << "Opening settings dialog";
    SettingsDialog dialog(app_, this);
    dialog.setStyleSheet(this->styleSheet());

    if (dialog.exec() == QDialog::Accepted) {
        qInfo() << "Settings saved by user";
        if (dialog.migrateNowRequested()) {
            emit dataMigrationRequested();
        } else if (dialog.needsRestart()) {
            QMessageBox::information(this, tr("Restart Required"),
                tr("Some changes (network ports or data directory) will take effect "
                   "after restarting the "
                   "application."));
        }
        saveSettings();
    }
}

void MainWindow::showAbout()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("About Rats Search Adv"));
    dialog.setFixedSize(420, 380);
    dialog.setStyleSheet(this->styleSheet());

    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    layout->setSpacing(12);
    layout->setContentsMargins(32, 24, 32, 24);

    QLabel* logoLabel = new QLabel("🐀");
    logoLabel->setAlignment(Qt::AlignCenter);
    logoLabel->setObjectName("aboutLogoLabel");
    layout->addWidget(logoLabel);

    QLabel* titleLabel = new QLabel(QString("Rats Search Adv %1").arg(RATSSEARCH_VERSION_STRING));
    titleLabel->setAlignment(Qt::AlignCenter);
    titleLabel->setObjectName("aboutTitleLabel");
    layout->addWidget(titleLabel);

    QLabel* subtitleLabel = new QLabel(tr("BitTorrent P2P Search Engine"));
    subtitleLabel->setAlignment(Qt::AlignCenter);
    subtitleLabel->setObjectName("subtitleLabel");
    layout->addWidget(subtitleLabel);

    QLabel* gitLabel = new QLabel(QString("Git: %1").arg(RATSSEARCH_GIT_DESCRIBE));
    gitLabel->setAlignment(Qt::AlignCenter);
    gitLabel->setObjectName("hintLabel");
    layout->addWidget(gitLabel);

    layout->addSpacing(8);

    QLabel* descLabel = new QLabel(QString(tr("Built with Qt %1 and librats\n\n"
                                              "A powerful decentralized torrent search engine\n"
                                              "with DHT crawling and full-text search."))
            .arg(qVersion()));
    descLabel->setAlignment(Qt::AlignCenter);
    descLabel->setWordWrap(true);
    layout->addWidget(descLabel);

    layout->addSpacing(8);

    QLabel* copyrightLabel = new QLabel(tr("Copyright © 2026"));
    copyrightLabel->setAlignment(Qt::AlignCenter);
    copyrightLabel->setObjectName("hintLabel");
    layout->addWidget(copyrightLabel);

    QLabel* linkLabel
        = new QLabel(QString("<a href='https://github.com/MikiyaKkt/rats-search-DEV'>%1</a>").arg(tr("GitHub Repository")));
    linkLabel->setAlignment(Qt::AlignCenter);
    linkLabel->setObjectName("linkLabel");
    linkLabel->setOpenExternalLinks(true);
    layout->addWidget(linkLabel);

    layout->addStretch();

    QPushButton* okButton = new QPushButton(tr("OK"));
    okButton->setFixedWidth(100);
    connect(okButton, &QPushButton::clicked, &dialog, &QDialog::accept);

    QHBoxLayout* buttonLayout = new QHBoxLayout();
    buttonLayout->addStretch();
    buttonLayout->addWidget(okButton);
    buttonLayout->addStretch();
    layout->addLayout(buttonLayout);

    dialog.exec();
}

void MainWindow::showChangelog()
{
    qInfo() << "Showing changelog dialog";

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Changelog - What's New"));
    dialog.setMinimumSize(650, 550);
    dialog.setStyleSheet(this->styleSheet());

    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    layout->setSpacing(16);
    layout->setContentsMargins(24, 24, 24, 24);

    QHBoxLayout* headerLayout = new QHBoxLayout();

    QLabel* iconLabel = new QLabel("📋");
    iconLabel->setObjectName("aboutLogoLabel");
    headerLayout->addWidget(iconLabel);

    QLabel* titleLabel = new QLabel(tr("Changelog"));
    titleLabel->setObjectName("aboutTitleLabel");
    headerLayout->addWidget(titleLabel);

    headerLayout->addStretch();

    QLabel* versionLabel = new QLabel(QString("v%1").arg(RATSSEARCH_VERSION_STRING));
    versionLabel->setObjectName("subtitleLabel");
    headerLayout->addWidget(versionLabel);

    layout->addLayout(headerLayout);

    QLabel* subtitleLabel = new QLabel(tr("Recent changes and updates to Rats Search Adv"));
    subtitleLabel->setObjectName("hintLabel");
    layout->addWidget(subtitleLabel);

    QTextEdit* changelogText = new QTextEdit();
    changelogText->setReadOnly(true);
    changelogText->setMinimumHeight(350);

    QString changelogContent;
    QFile resourceFile(":/CHANGELOG.md");
    if (resourceFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        changelogContent = QString::fromUtf8(resourceFile.readAll());
        resourceFile.close();
    } else {
        QString appPath = QApplication::applicationDirPath();
        QFile localFile(appPath + "/CHANGELOG.md");
        if (localFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            changelogContent = QString::fromUtf8(localFile.readAll());
            localFile.close();
        } else {
            QFile devFile("CHANGELOG.md");
            if (devFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
                changelogContent = QString::fromUtf8(devFile.readAll());
                devFile.close();
            }
        }
    }

    if (changelogContent.isEmpty())
        changelogContent = tr("# Changelog\n\nNo changelog available.");

    changelogText->setMarkdown(changelogContent);
    layout->addWidget(changelogText, 1);

    QHBoxLayout* buttonLayout = new QHBoxLayout();
    buttonLayout->addStretch();

    QPushButton* closeBtn = new QPushButton(tr("Close"));
    closeBtn->setMinimumWidth(100);
    closeBtn->setCursor(Qt::PointingHandCursor);
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    buttonLayout->addWidget(closeBtn);
    layout->addLayout(buttonLayout);

    dialog.exec();
}

// ============================================================================
// Torrent management (add / create)
// ============================================================================

void MainWindow::addTorrentFile()
{
    if (showRunningTorrentImport())
        return;
    auto paths = QFileDialog::getOpenFileNames(this, tr("Select torrent files"),
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),
        tr("Torrent Files (*.torrent *.TORRENT);;All Files (*)"));
    if (!paths.isEmpty())
        showTorrentFileImport(std::move(paths), false);
}

void MainWindow::addTorrentDirectory()
{
    if (showRunningTorrentImport())
        return;
    const auto path = QFileDialog::getExistingDirectory(this, tr("Select a torrent folder"),
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation), QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (!path.isEmpty())
        showTorrentFileImport({path}, true);
}

bool MainWindow::showRunningTorrentImport()
{
    if (!app_->fileImporter()->busy())
        return false;
    if (fileImportDialog_) {
        fileImportDialog_->show();
        fileImportDialog_->raise();
        fileImportDialog_->activateWindow();
    }
    return true;
}

void MainWindow::showTorrentFileImport(QStringList paths, bool includesDirectory)
{
    if (showRunningTorrentImport())
        return;
    if (fileImportDialog_)
        fileImportDialog_->close();
    fileImportDialog_ = new TorrentImportDialog(app_, std::move(paths), includesDirectory, this);
    fileImportDialog_->show();
}

void MainWindow::addMagnetLinks()
{
    if (!magnetImportDialog_)
        magnetImportDialog_ = new TorrentImportDialog(app_, this);
    magnetImportDialog_->show();
    magnetImportDialog_->raise();
    magnetImportDialog_->activateWindow();
}

void MainWindow::createTorrent()
{
    qInfo() << "Create torrent dialog opened";

    QMenu menu(this);
    menu.setStyleSheet(this->styleSheet());

    QAction* fileAction = menu.addAction(tr("📄 Create from File..."));
    QAction* folderAction = menu.addAction(tr("📁 Create from Folder..."));
    menu.addSeparator();
    QAction* cancelAction = menu.addAction(tr("❌ Cancel"));

    QAction* selected = menu.exec(QCursor::pos());
    if (selected == cancelAction || selected == nullptr)
        return;

    QString path;
    if (selected == fileAction) {
        path = QFileDialog::getOpenFileName(this, tr("Select File to Create Torrent From"),
            QStandardPaths::writableLocation(QStandardPaths::HomeLocation), tr("All Files (*)"));
    } else if (selected == folderAction) {
        path = QFileDialog::getExistingDirectory(this, tr("Select Folder to Create Torrent From"),
            QStandardPaths::writableLocation(QStandardPaths::HomeLocation));
    }

    if (path.isEmpty())
        return;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Create Torrent"));
    dialog.setMinimumWidth(450);
    dialog.setStyleSheet(this->styleSheet());

    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    layout->setSpacing(12);
    layout->setContentsMargins(20, 20, 20, 20);

    QLabel* pathLabel = new QLabel(tr("Source: %1").arg(QFileInfo(path).fileName()));
    pathLabel->setWordWrap(true);
    pathLabel->setObjectName("subtitleLabel");
    layout->addWidget(pathLabel);

    QLabel* trackersLabel = new QLabel(tr("Trackers (one per line, optional):"));
    layout->addWidget(trackersLabel);

    QTextEdit* trackersEdit = new QTextEdit();
    trackersEdit->setObjectName("monoEdit"); // one URL per line reads better fixed-width
    trackersEdit->setPlaceholderText("udp://tracker.example.com:6969/announce\nhttp://tracker2.example.com/"
                                     "announce");
    trackersEdit->setMaximumHeight(80);
    layout->addWidget(trackersEdit);

    QLabel* commentLabel = new QLabel(tr("Comment (optional):"));
    layout->addWidget(commentLabel);

    QLineEdit* commentEdit = new QLineEdit();
    commentEdit->setPlaceholderText(tr("Created with Rats Search Adv"));
    layout->addWidget(commentEdit);

    QCheckBox* seedCheckBox = new QCheckBox(tr("Start seeding immediately"));
    seedCheckBox->setChecked(true);
    layout->addWidget(seedCheckBox);

    QProgressBar* progressBar = new QProgressBar();
    progressBar->setVisible(false);
    progressBar->setFormat(tr("Hashing pieces... %p%"));
    layout->addWidget(progressBar);

    QLabel* statusLabel = new QLabel();
    statusLabel->setObjectName("hintLabel");
    layout->addWidget(statusLabel);

    layout->addStretch();

    QHBoxLayout* buttonLayout = new QHBoxLayout();
    QPushButton* cancelBtn = new QPushButton(tr("Cancel"));
    QPushButton* createBtn = new QPushButton(tr("🔨 Create Torrent"));
    createBtn->setObjectName("primaryButton");

    buttonLayout->addStretch();
    buttonLayout->addWidget(cancelBtn);
    buttonLayout->addWidget(createBtn);
    layout->addLayout(buttonLayout);

    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);

    connect(createBtn, &QPushButton::clicked, [&]() {
        if (!app_->creator()) {
            QMessageBox::warning(this, tr("Error"), tr("Torrent creator not available"));
            return;
        }

        createBtn->setEnabled(false);
        cancelBtn->setEnabled(false);
        progressBar->setVisible(true);
        progressBar->setValue(0);
        statusLabel->setText(tr("Creating torrent..."));

        QStringList trackers;
        QString trackersText = trackersEdit->toPlainText().trimmed();
        if (!trackersText.isEmpty()) {
            trackers = trackersText.split('\n', Qt::SkipEmptyParts);
            for (QString& t : trackers)
                t = t.trimmed();
            trackers.removeAll("");
        }

        QString comment = commentEdit->text().trimmed();
        if (comment.isEmpty())
            comment = "Created with Rats Search Adv";

        auto progressCallback = [progressBar](int current, int total) {
            if (total > 0) {
                int percent = (current * 100) / total;
                QMetaObject::invokeMethod(
                    progressBar, [progressBar, percent]() { progressBar->setValue(percent); }, Qt::QueuedConnection);
            }
        };

        // TorrentCreator hashes the content, starts seeding and registers the
        // download. This is a blocking call (hashing) — acceptable for the modal.
        QString hash = app_->creator()->createAndSeed(path, trackers, comment,
            /*saveTorrentFilePath*/ QString(), progressCallback);

        if (!hash.isEmpty()) {
            statusLabel->setText(tr("✅ Torrent created successfully!"));
            QMessageBox::information(
                &dialog, tr("Torrent Created"), tr("Torrent created and seeding.\n\nHash: %1").arg(hash));
            dialog.accept();
        } else {
            statusLabel->setText(tr("❌ Failed to create torrent"));
            createBtn->setEnabled(true);
            cancelBtn->setEnabled(true);
            QMessageBox::warning(&dialog, tr("Error"), tr("Failed to create torrent."));
        }
    });

    dialog.exec();
}

// ============================================================================
// Whole-database replication
// ============================================================================

QString MainWindow::databaseSyncStatusText(const QJsonObject& info) const
{
    const QString stage = info["stage"].toString();
    const qint64 processed = info["processed"].toVariant().toLongLong();
    const qint64 total = info["total"].toVariant().toLongLong();
    const qint64 bytes = info["bytes"].toVariant().toLongLong();
    const qint64 totalBytes = info["totalBytes"].toVariant().toLongLong();

    if (stage == QLatin1String("transferring")) {
        // Worth saying out loud: a pull that broke at 6 of 9 GB shows 66% from its
        // first second, and without a word for it that reads like a stuck transfer.
        const bool continued = info["resumedFrom"].toVariant().toLongLong() > 0;
        if (totalBytes > 0) {
            return (continued ? tr("Continuing database transfer: %1 / %2 (%3%)")
                              : tr("Transferring database: %1 / %2 (%3%)"))
                .arg(rats::ui::formatSize(bytes), rats::ui::formatSize(totalBytes))
                .arg((bytes * 100) / totalBytes);
        }
        return (continued ? tr("Continuing database transfer: %1") : tr("Transferring database: %1"))
            .arg(rats::ui::formatSize(bytes));
    }
    if (stage == QLatin1String("waiting") || stage == QLatin1String("preparing"))
        return tr("Waiting for the peer to prepare its database…");

    const QString what = stage == QLatin1String("exporting") ? tr("Exporting database") : tr("Importing database");
    if (total > 0)
        return tr("%1: %2 / %3 (%4%)").arg(what).arg(processed).arg(total).arg((processed * 100) / total);
    return tr("%1: %n torrent(s)", nullptr, static_cast<int>(processed)).arg(what);
}

QString MainWindow::databaseServeStatusText(const QJsonObject& info) const
{
    const int sending = info["sending"].toInt();
    const int waiting = info["waiting"].toInt();

    if (info["generating"].toBool()) {
        const qint64 processed = info["processed"].toVariant().toLongLong();
        const qint64 total = info["total"].toVariant().toLongLong();
        if (total > 0) {
            return tr("Preparing the database for %n peer(s): %1%", nullptr, qMax(1, waiting))
                .arg((processed * 100) / total);
        }
        return tr("Preparing the database for %n peer(s)...", nullptr, qMax(1, waiting));
    }
    if (sending > 0)
        return tr("Sharing the database with %n peer(s)...", nullptr, sending);
    // Nothing to say: leave whatever the user's own operation put there.
    return QString();
}

void MainWindow::exportDatabase()
{
    if (!app_->api())
        return;

    const QString suggested = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
                                  .absoluteFilePath(QStringLiteral("rats-index-%1.ratsdb")
                                          .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd"))));

    const QString path = QFileDialog::getSaveFileName(
        this, tr("Export Database"), suggested, tr("Rats Database (*.ratsdb);;All Files (*)"));
    if (path.isEmpty())
        return;

    app_->api()->call("database.export", QJsonObject { { "path", path } }, [this](const Result& response) {
        if (!response.ok()) {
            QMessageBox::warning(
                this, tr("Export Database"), tr("Could not start the export.\n\n%1").arg(response.error()));
        }
        // Progress and the final summary arrive through the sync service signals
        // wired in the constructor.
    });
}

void MainWindow::importDatabase()
{
    if (!app_->api())
        return;

    const QString path = QFileDialog::getOpenFileName(this, tr("Import Database"),
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),
        tr("Rats Database (*.ratsdb);;All Files (*)"));
    if (path.isEmpty())
        return;

    // Importing merges — nothing local is replaced — but a foreign index can be
    // huge and carry content this user filters out, so both facts are stated
    // before it starts.
    QMessageBox confirm(this);
    confirm.setIcon(QMessageBox::Question);
    confirm.setWindowTitle(tr("Import Database"));
    confirm.setText(tr("Merge this database into your index?"));
    confirm.setInformativeText(
        tr("Torrents you already have are kept; only new ones are added.\n\n%1").arg(QFileInfo(path).fileName()));
    confirm.setStandardButtons(QMessageBox::Yes | QMessageBox::Cancel);
    confirm.setDefaultButton(QMessageBox::Yes);

    QCheckBox* filterBox = new QCheckBox(tr("Apply my content filters to the imported torrents"), &confirm);
    filterBox->setChecked(true);
    confirm.setCheckBox(filterBox);

    if (confirm.exec() != QMessageBox::Yes)
        return;

    app_->api()->call("database.import", QJsonObject { { "path", path }, { "applyFilters", filterBox->isChecked() } },
        [this](const Result& response) {
            if (!response.ok()) {
                QMessageBox::warning(
                    this, tr("Import Database"), tr("Could not start the import.\n\n%1").arg(response.error()));
            }
        });
}

void MainWindow::pullDatabaseFromPeer()
{
    if (!app_->api())
        return;

    // database.peers, not peers.list: a peer that does not share its database can
    // only answer with a refusal, so offering it as a choice would be a dead end.
    app_->api()->call("database.peers", QJsonObject {}, [this](const Result& response) {
        if (!response.ok()) {
            QMessageBox::warning(this, tr("Download Database"), response.error());
            return;
        }

        const QJsonArray peers = response.data().toArray();
        if (peers.isEmpty()) {
            QMessageBox::information(this, tr("Download Database"),
                tr("None of the connected peers is sharing its database.\n\n"
                   "Sharing is something each user enables for themselves, and older clients do not support "
                   "it at all. Try again later, or import a database file instead."));
            return;
        }

        // Label each peer with what it claims to hold, so the choice is informed
        // rather than a list of hex ids.
        QStringList labels;
        QStringList ids;
        for (const QJsonValue& value : peers) {
            const QJsonObject peer = value.toObject();
            const QString id = peer["peerId"].toString();
            const qint64 torrents = peer["torrents"].toVariant().toLongLong();
            ids << id;
            labels << tr("%1… — %n torrent(s) (%2)", nullptr, static_cast<int>(torrents))
                          .arg(id.left(12))
                          .arg(peer["clientVersion"].toString());
        }

        bool accepted = false;
        const QString chosen = QInputDialog::getItem(
            this, tr("Download Database"), tr("Ask which peer for its whole index?"), labels, 0, false, &accepted);
        if (!accepted || chosen.isEmpty())
            return;

        const int index = labels.indexOf(chosen);
        if (index < 0)
            return;

        app_->api()->call("database.pull", QJsonObject { { "peer", ids.at(index) } }, [this](const Result& result) {
            if (!result.ok()) {
                QMessageBox::warning(
                    this, tr("Download Database"), tr("Could not ask the peer.\n\n%1").arg(result.error()));
            }
        });
    });
}

// ============================================================================
// System tray
// ============================================================================

void MainWindow::setupSystemTray()
{
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        qWarning() << "System tray is not available";
        return;
    }

    trayIcon = new QSystemTrayIcon(this);
    trayIcon->setIcon(QIcon(":/images/icon.png"));
    trayIcon->setToolTip(tr("Rats Search Adv - P2P Torrent Search Engine"));

    trayMenu = new QMenu(this);
    trayMenu->setStyleSheet(this->styleSheet());

    QAction* showAction = trayMenu->addAction(tr("Show Window"));
    connect(showAction, &QAction::triggered, this, &MainWindow::toggleWindowVisibility);

    trayMenu->addSeparator();

    QAction* settingsAction = trayMenu->addAction(tr("Settings"));
    connect(settingsAction, &QAction::triggered, [this]() {
        show();
        activateWindow();
        showSettings();
    });

    trayMenu->addSeparator();

    QAction* quitAction = trayMenu->addAction(tr("Quit"));
    connect(quitAction, &QAction::triggered, [this]() {
        if (app_->config())
            app_->config()->setTrayOnClose(false); // Force actual close
        close();
    });

    trayIcon->setContextMenu(trayMenu);
    connect(trayIcon, &QSystemTrayIcon::activated, this, &MainWindow::onTrayIconActivated);
    trayIcon->show();
}

void MainWindow::onTrayIconActivated(QSystemTrayIcon::ActivationReason reason)
{
    switch (reason) {
    case QSystemTrayIcon::Trigger:
    case QSystemTrayIcon::DoubleClick:
        toggleWindowVisibility();
        break;
    default:
        break;
    }
}

void MainWindow::toggleWindowVisibility()
{
    if (isVisible() && !isMinimized())
        hide();
    else
        bringToFront();
}

void MainWindow::bringToFront()
{
    show();
    setWindowState(windowState() & ~Qt::WindowMinimized);
    activateWindow();
    raise();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    // Clicking (or tabbing into) an empty search field shows the recent
    // queries, the way a browser address bar does. The popup is deferred to the
    // next event-loop turn: opening it from inside the press handler would let
    // the very same click close it again.
    if (watched == searchLineEdit && searchLineEdit->text().isEmpty()) {
        bool wantsHistory = event->type() == QEvent::MouseButtonPress;
        // Only *deliberate* keyboard navigation counts — the search field also
        // takes focus when the window opens, and greeting the user with a
        // dropdown at launch is not what they asked for.
        if (event->type() == QEvent::FocusIn)
            wantsHistory = static_cast<QFocusEvent*>(event)->reason() == Qt::TabFocusReason;
        if (wantsHistory)
            QTimer::singleShot(0, this, &MainWindow::showSearchHistoryPopup);
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);

    if (event->type() == QEvent::WindowStateChange) {
        bool minimizeToTray = app_ && app_->config() ? app_->config()->trayOnMinimize() : false;
        if (isMinimized() && minimizeToTray && trayIcon && trayIcon->isVisible()) {
            QTimer::singleShot(0, this, &QWidget::hide);
            if (trayIcon && !trayNotificationShown_) {
                trayIcon->showMessage(tr("Rats Search Adv"), tr("Application minimized to tray. Click to restore."),
                    QSystemTrayIcon::Information, 2000);
                trayNotificationShown_ = true;
            }
        }
    }
}

// ============================================================================
// Settings persistence. Window/UI state lives in QSettings: it is per-machine
// view state, not a setting — config is owned by ConfigStore.
// ============================================================================

namespace {
// Section widths only, not QHeaderView::saveState(): that blob also carries the
// sort indicator, and restoring it would show a sort arrow the model never
// applied (TorrentTableWidget deliberately starts with none). The stretched
// last section is sized by the view, so its stored width is skipped.
void saveColumnWidths(QSettings& settings, const QString& key, const QHeaderView* header)
{
    QVariantList widths;
    for (int i = 0; i < header->count(); ++i)
        widths << header->sectionSize(i);
    settings.setValue(key, widths);
}

void restoreColumnWidths(const QSettings& settings, const QString& key, QHeaderView* header)
{
    const QVariantList widths = settings.value(key).toList();
    const int count = header->stretchLastSection() ? header->count() - 1 : header->count();
    for (int i = 0; i < widths.size() && i < count; ++i) {
        const int width = widths.at(i).toInt();
        if (width > 0)
            header->resizeSection(i, width);
    }
}

QList<int> toSizes(const QVariant& value)
{
    QList<int> sizes;
    for (const QVariant& v : value.toList())
        sizes << v.toInt();
    return sizes;
}

QVariantList fromSizes(const QList<int>& sizes)
{
    QVariantList list;
    for (int size : sizes)
        list << size;
    return list;
}

// Combos are stored by item data, not index, so reordering or adding items
// cannot silently select a different entry. The INI and registry backends hand
// numbers back as strings, which findData() would never match against the
// size units' qint64, so the value is converted to the items' type first.
void restoreComboData(const QSettings& settings, const QString& key, QComboBox* combo)
{
    if (!settings.contains(key) || combo->count() == 0)
        return;
    QVariant value = settings.value(key);
    if (!value.convert(combo->itemData(0).metaType()))
        return;
    const int index = combo->findData(value);
    if (index >= 0)
        combo->setCurrentIndex(index);
}
} // namespace

void MainWindow::loadSettings()
{
    QSettings settings("RatsSearch", "RatsSearch");
    if (settings.contains("window/geometry"))
        restoreGeometry(settings.value("window/geometry").toByteArray());
    if (settings.contains("window/state"))
        restoreState(settings.value("window/state").toByteArray());

    const QList<int> detailsSizes = toSizes(settings.value("window/detailsSplitter"));
    if (detailsSizes.size() == 2 && !detailsSizes.contains(0)) {
        detailsSplitterSizes_ = detailsSizes;
        mainSplitter->setSizes(detailsSplitterSizes_);
    }
    // Applied whenever the files panel is shown.
    const QList<int> filesSizes = toSizes(settings.value("window/filesSplitter"));
    if (filesSizes.size() == 2 && !filesSizes.contains(0))
        filesSplitterSizes_ = filesSizes;

    restoreColumnWidths(settings, "columns/search", resultsTableView->horizontalHeader());
    restoreColumnWidths(settings, "columns/top", topTorrentsWidget->columnHeader());
    restoreColumnWidths(settings, "columns/feed", feedWidget->columnHeader());
    restoreColumnWidths(settings, "columns/favorites", favoritesWidget->columnHeader());

    restoreComboData(settings, "search/type", typeComboBox);
    restoreComboData(settings, "search/sort", sortComboBox);
    hideFavoritesCheckBox->setChecked(settings.value("search/hideFavorites", false).toBool());
    // Units before values, so the max-below-min correction in
    // updateSearchFiltersButton() compares the real byte counts.
    restoreComboData(settings, "search/sizeMinUnit", sizeMinUnit);
    restoreComboData(settings, "search/sizeMaxUnit", sizeMaxUnit);
    sizeMinSpin->setValue(settings.value("search/sizeMin", 0.0).toDouble());
    sizeMaxSpin->setValue(settings.value("search/sizeMax", 0.0).toDouble());
    filesMinSpin->setValue(settings.value("search/filesMin", 0).toInt());
    filesMaxSpin->setValue(settings.value("search/filesMax", 0).toInt());

    qInfo() << "Window settings loaded";
}

void MainWindow::saveSettings()
{
    if (app_ && app_->config())
        app_->config()->save();

    QSettings settings("RatsSearch", "RatsSearch");
    settings.setValue("window/geometry", saveGeometry());
    settings.setValue("window/state", saveState());

    // The constructor bails out before setupUi() when the agreement is declined,
    // and the destructor still lands here.
    if (resultsTableView) {
        settings.setValue("window/detailsSplitter", fromSizes(detailsSplitterSizes_));
        settings.setValue("window/filesSplitter", fromSizes(filesSplitterSizes_));

        saveColumnWidths(settings, "columns/search", resultsTableView->horizontalHeader());
        saveColumnWidths(settings, "columns/top", topTorrentsWidget->columnHeader());
        saveColumnWidths(settings, "columns/feed", feedWidget->columnHeader());
        saveColumnWidths(settings, "columns/favorites", favoritesWidget->columnHeader());

        settings.setValue("search/type", typeComboBox->currentData());
        settings.setValue("search/sort", sortComboBox->currentData());
        settings.setValue("search/hideFavorites", hideFavoritesCheckBox->isChecked());
        settings.setValue("search/sizeMin", sizeMinSpin->value());
        settings.setValue("search/sizeMinUnit", sizeMinUnit->currentData());
        settings.setValue("search/sizeMax", sizeMaxSpin->value());
        settings.setValue("search/sizeMaxUnit", sizeMaxUnit->currentData());
        settings.setValue("search/filesMin", filesMinSpin->value());
        settings.setValue("search/filesMax", filesMaxSpin->value());
    }
    settings.sync();

    qInfo() << "Settings saved";
}

// ============================================================================
// Update management
// ============================================================================

void MainWindow::checkForUpdates()
{
    if (!app_->updates())
        return;
    auto* updates = app_->updates();

    showStatusMessage(tr("Checking for updates..."), 3000);

    disconnect(updates, &UpdateService::noUpdateAvailable, nullptr, nullptr);

    connect(
        updates, &UpdateService::noUpdateAvailable, this,
        [this]() {
            QMessageBox::information(this, tr("No Updates Available"),
                tr("You are running the latest version of Rats Search Adv (%1).").arg(UpdateService::currentVersion()));
        },
        Qt::SingleShotConnection);

    updates->checkForUpdates();
}

void MainWindow::onUpdateAvailable(const QString& version, const QString& releaseNotes)
{
    auto* updates = app_->updates();
    if (!updates)
        return;

    qInfo() << "Update available:" << version << "current:" << UpdateService::currentVersion();

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Update Available"));
    dialog.setMinimumSize(500, 400);
    dialog.setStyleSheet(this->styleSheet());

    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    layout->setSpacing(16);
    layout->setContentsMargins(24, 24, 24, 24);

    QLabel* headerLabel = new QLabel(QString("🎉 %1").arg(tr("New Version Available!")));
    headerLabel->setObjectName("headerLabel");
    layout->addWidget(headerLabel);

    QLabel* versionLabel = new QLabel(tr("A new version of Rats Search Adv is available.\n\n"
                                         "Current version: %1\n"
                                         "New version: %2")
            .arg(UpdateService::currentVersion(), version));
    layout->addWidget(versionLabel);

    if (!releaseNotes.isEmpty()) {
        QLabel* notesHeaderLabel = new QLabel(tr("What's new:"));
        layout->addWidget(notesHeaderLabel);

        QTextEdit* notesEdit = new QTextEdit();
        notesEdit->setReadOnly(true);
        notesEdit->setMarkdown(releaseNotes);
        notesEdit->setMaximumHeight(150);
        layout->addWidget(notesEdit);
    }

    QProgressBar* progressBar = new QProgressBar();
    progressBar->setVisible(false);
    progressBar->setTextVisible(true);
    progressBar->setFormat(tr("Downloading... %p%"));
    layout->addWidget(progressBar);

    QLabel* statusLabel = new QLabel();
    statusLabel->setObjectName("subtitleLabel");
    layout->addWidget(statusLabel);

    layout->addStretch();

    QHBoxLayout* buttonLayout = new QHBoxLayout();

    QPushButton* laterBtn = new QPushButton(tr("Remind Me Later"));
    laterBtn->setObjectName("secondaryButton");

    QPushButton* downloadBtn = new QPushButton(tr("Download && Install"));
    downloadBtn->setObjectName("successButton");

    buttonLayout->addWidget(laterBtn);
    buttonLayout->addStretch();
    buttonLayout->addWidget(downloadBtn);
    layout->addLayout(buttonLayout);

    connect(laterBtn, &QPushButton::clicked, &dialog, &QDialog::reject);

    connect(downloadBtn, &QPushButton::clicked, [&]() {
        downloadBtn->setEnabled(false);
        laterBtn->setText(tr("Cancel"));
        progressBar->setVisible(true);
        statusLabel->setText(tr("Starting download..."));

        connect(updates, &UpdateService::downloadProgressChanged, progressBar, &QProgressBar::setValue);

        connect(updates, &UpdateService::stateChanged, [statusLabel](UpdateService::UpdateState state) {
            switch (state) {
            case UpdateService::UpdateState::Downloading:
                statusLabel->setText(tr("Downloading update..."));
                break;
            case UpdateService::UpdateState::Extracting:
                statusLabel->setText(tr("Extracting update..."));
                break;
            case UpdateService::UpdateState::ReadyToInstall:
                statusLabel->setText(tr("Ready to install!"));
                break;
            case UpdateService::UpdateState::Error:
                statusLabel->setText(tr("Error occurred"));
                break;
            default:
                break;
            }
        });

        updates->downloadUpdate();
    });

    // Just close the dialog; the install prompt is driven by the global
    // updateReady handler wired in connectServiceSignals().
    connect(updates, &UpdateService::updateReady, &dialog, &QDialog::accept);

    connect(
        updates, &UpdateService::errorOccurred, &dialog, [statusLabel, downloadBtn, laterBtn](const QString& error) {
            statusLabel->setText(tr("Error: %1").arg(error));
            downloadBtn->setEnabled(true);
            downloadBtn->setText(tr("Retry"));
            laterBtn->setText(tr("Close"));
        });

    dialog.exec();
}

void MainWindow::onUpdateDownloadProgress(int percent)
{
    showStatusMessage(tr("Downloading update: %1%").arg(percent), 1000);
}

void MainWindow::onUpdateReady()
{
    qInfo() << "Update downloaded and ready to install";

    QMessageBox::StandardButton reply = QMessageBox::question(this, tr("Install Update"),
        tr("The update has been downloaded and is ready to install.\n\n"
           "The application will close and restart automatically.\n\n"
           "Do you want to install the update now?"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);

    if (reply == QMessageBox::Yes) {
        qInfo() << "User accepted update installation, preparing to restart...";
        saveSettings();

        // The service only launches the external updater; shutting the app down
        // is the frontend's job. Bail out if it failed to start so we don't close
        // the app with no updater running.
        if (!app_->updates() || !app_->updates()->executeUpdateScript())
            return;

        // From here the shutdown is non-negotiable: mark it so closeEvent() stops
        // prompting or hiding to tray. closeAllWindows() then tears every window
        // down — including any nested modal loop (e.g. the download dialog still
        // in exec()) — and each window's closeEvent drives the actual quit.
        // main()'s exec() returns and app_->stop() releases the database/searchd
        // locks; the updater, blocked waiting for us to exit, then proceeds.
        updateInstalling_ = true;
        QApplication::closeAllWindows();
    }
}

void MainWindow::onUpdateError(const QString& error)
{
    showStatusMessage(tr("Update error: %1").arg(error), 5000);
}

// ============================================================================
// GitHub helpers
// ============================================================================

void MainWindow::reportBug()
{
    QString body
        = QString("**Describe the bug**\n"
                  "A clear description of what the bug is.\n\n"
                  "**To Reproduce**\n"
                  "Steps to reproduce the behavior:\n"
                  "1. Go to '...'\n"
                  "2. Click on '...'\n"
                  "3. See error\n\n"
                  "**Expected behavior**\n"
                  "What you expected to happen.\n\n"
                  "**Screenshots**\n"
                  "If applicable, add screenshots.\n\n"
                  "**Environment:**\n"
                  "- App Version: %1\n"
                  "- Git: %2\n"
                  "- OS: %3\n"
                  "- Qt: %4\n")
              .arg(RATSSEARCH_VERSION_STRING, RATSSEARCH_GIT_DESCRIBE, QSysInfo::prettyProductName(), qVersion());

    QUrl url("https://github.com/MikiyaKkt/rats-search-DEV/issues/new");
    QUrlQuery query;
    query.addQueryItem("labels", "bug");
    query.addQueryItem("title", "[Bug] ");
    query.addQueryItem("body", body);
    url.setQuery(query);

    QDesktopServices::openUrl(url);
}

void MainWindow::requestFeature()
{
    QString body = QString("**Is your feature request related to a problem?**\n"
                           "A clear description of the problem.\n\n"
                           "**Describe the solution you'd like**\n"
                           "What you want to happen.\n\n"
                           "**Additional context**\n"
                           "Any other context or screenshots.\n\n"
                           "---\n"
                           "App Version: %1\n")
                       .arg(RATSSEARCH_VERSION_STRING);

    QUrl url("https://github.com/MikiyaKkt/rats-search-DEV/issues/new");
    QUrlQuery query;
    query.addQueryItem("labels", "enhancement");
    query.addQueryItem("title", "[Feature] ");
    query.addQueryItem("body", body);
    url.setQuery(query);

    QDesktopServices::openUrl(url);
}

// ============================================================================
// End User License Agreement
// ============================================================================

bool MainWindow::showAgreementDialog()
{
    qInfo() << "Showing End User License Agreement dialog";

    rats::app::ConfigStore* config = app_->config();

    QDialog dialog;
    dialog.setWindowTitle(tr("End User License Agreement"));
    dialog.setMinimumSize(700, 600);
    dialog.setModal(true);

    // Shown before MainWindow is styled, so it cannot inherit a sheet.
    if (config) {
        rats::ui::Theme::instance().setFont(config->uiFontFamily(), config->uiFontScale());
    }
    rats::ui::Theme::instance().setDark(config && config->darkMode());
    dialog.setStyleSheet(rats::ui::Theme::instance().styleSheet());

    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    layout->setSpacing(16);
    layout->setContentsMargins(24, 24, 24, 24);

    QHBoxLayout* headerLayout = new QHBoxLayout();

    QLabel* logoLabel = new QLabel("🐀");
    logoLabel->setObjectName("aboutLogoLabel");
    headerLayout->addWidget(logoLabel);

    QLabel* titleLabel = new QLabel(tr("Rats Search Adv - License Agreement"));
    titleLabel->setObjectName("aboutTitleLabel");
    headerLayout->addWidget(titleLabel);
    headerLayout->addStretch();
    layout->addLayout(headerLayout);

    QLabel* subtitleLabel = new QLabel(tr("Please read and accept the following End User License "
                                          "Agreement before using this software."));
    subtitleLabel->setWordWrap(true);
    subtitleLabel->setObjectName("subtitleLabel");
    layout->addWidget(subtitleLabel);

    QTextEdit* agreementText = new QTextEdit();
    agreementText->setReadOnly(true);
    agreementText->setMinimumHeight(350);

    QString agreementContent;
    QFile resourceFile(":/AGREEMENT.md");
    if (resourceFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        agreementContent = QString::fromUtf8(resourceFile.readAll());
        resourceFile.close();
    } else {
        QString appPath = QApplication::applicationDirPath();
        QFile localFile(appPath + "/AGREEMENT.md");
        if (localFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            agreementContent = QString::fromUtf8(localFile.readAll());
            localFile.close();
        } else {
            QFile devFile("AGREEMENT.md");
            if (devFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
                agreementContent = QString::fromUtf8(devFile.readAll());
                devFile.close();
            }
        }
    }

    if (agreementContent.isEmpty()) {
        agreementContent = R"(# END USER LICENSE AGREEMENT

**IMPORTANT — READ CAREFULLY BEFORE USING THIS SOFTWARE**

By using Rats Search Adv, you acknowledge and agree that:

1. **ASSUMPTION OF RISK**: You assume ALL risks associated with the use of this Software, including legal, security, and privacy risks.

2. **CONTENT RESPONSIBILITY**: You are SOLELY responsible for determining the legality of any content you access, download, or share.

3. **NO WARRANTIES**: The Software is provided "AS IS" without warranty of any kind.

4. **NO LIABILITY**: The Developers shall not be liable for any damages arising from your use of the Software.

5. **COMPLIANCE**: You agree to comply with all applicable laws and regulations.

6. **INDEMNIFICATION**: You agree to indemnify and hold harmless the Developers from any claims arising from your use of the Software.

**IF YOU DO NOT AGREE TO THESE TERMS, DO NOT USE THIS SOFTWARE.**
)";
    }

    agreementText->setMarkdown(agreementContent);
    layout->addWidget(agreementText, 1);

    QCheckBox* readCheckbox = new QCheckBox(tr("I have read and understood the End User License Agreement"));
    layout->addWidget(readCheckbox);

    QLabel* warningLabel = new QLabel(tr("⚠️ By clicking 'I Accept', you acknowledge that you have "
                                         "read, understood, and agree to be bound by all "
                                         "terms and conditions of this Agreement. You accept full "
                                         "responsibility for your use of this Software."));
    warningLabel->setWordWrap(true);
    warningLabel->setObjectName("hintLabel");
    layout->addWidget(warningLabel);

    QHBoxLayout* buttonLayout = new QHBoxLayout();

    QPushButton* declineBtn = new QPushButton(tr("Decline && Exit"));
    declineBtn->setObjectName("dangerButton");
    declineBtn->setMinimumWidth(140);
    declineBtn->setCursor(Qt::PointingHandCursor);

    QPushButton* acceptBtn = new QPushButton(tr("I Accept"));
    acceptBtn->setObjectName("successButton");
    acceptBtn->setMinimumWidth(140);
    acceptBtn->setEnabled(false);
    acceptBtn->setCursor(Qt::PointingHandCursor);

    buttonLayout->addWidget(declineBtn);
    buttonLayout->addStretch();
    buttonLayout->addWidget(acceptBtn);
    layout->addLayout(buttonLayout);

    connect(readCheckbox, &QCheckBox::toggled, acceptBtn, &QPushButton::setEnabled);

    bool accepted = false;
    connect(declineBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(acceptBtn, &QPushButton::clicked, [&dialog, &accepted]() {
        accepted = true;
        dialog.accept();
    });

    dialog.exec();

    if (accepted) {
        qInfo() << "User accepted the End User License Agreement";
        if (config)
            config->setAgreementAccepted(true);
        return true;
    }
    qInfo() << "User declined the End User License Agreement";
    return false;
}
