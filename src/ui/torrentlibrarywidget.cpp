#include "torrentlibrarywidget.h"

#include "app/application.h"
#include "app/config_store.h"
#include "domain/content.h"
#include "net/torrent_engine.h"
#include "searchresultmodel.h"
#include "services/search_service.h"

#include <QComboBox>
#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QPointer>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableView>
#include <QVBoxLayout>
#include <iterator>

using rats::data::TorrentRepository;

TorrentLibraryWidget::TorrentLibraryWidget(QWidget* parent) : TorrentTableWidget(parent)
{
    using rats::domain::ContentType;
    tableView_->setSortingEnabled(false);
    tableView_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    auto* header = tableView_->horizontalHeader();
    header->setSectionsClickable(true);
    header->setSortIndicator(SearchResultModel::DateColumn, Qt::DescendingOrder);
    header->setSortIndicatorShown(true);
    connect(header, &QHeaderView::sortIndicatorChanged, this, &TorrentLibraryWidget::refresh);

    auto* controls = new QHBoxLayout;
    type_ = new QComboBox(this);
    type_->setAccessibleName(tr("Filter by content type"));
    type_->addItem(tr("All types"), QString());
    type_->addItem(tr("Video"), rats::domain::toString(ContentType::Video));
    type_->addItem(tr("Audio"), rats::domain::toString(ContentType::Audio));
    type_->addItem(tr("Books"), rats::domain::toString(ContentType::Books));
    type_->addItem(tr("Pictures"), rats::domain::toString(ContentType::Pictures));
    type_->addItem(tr("Software"), rats::domain::toString(ContentType::Software));
    type_->addItem(tr("Games"), rats::domain::toString(ContentType::Games));
    type_->addItem(tr("Archives"), rats::domain::toString(ContentType::Archive));
    connect(type_, &QComboBox::currentIndexChanged, this, &TorrentLibraryWidget::refresh);
    controls->addWidget(type_);
    auto* refreshButton = new QPushButton(tr("Refresh"), this);
    connect(refreshButton, &QPushButton::clicked, this, &TorrentLibraryWidget::refresh);
    controls->addWidget(refreshButton);
    controls->addStretch();
    pageSize_ = new QComboBox(this);
    pageSize_->setObjectName(QStringLiteral("libraryPageSize"));
    pageSize_->setAccessibleName(tr("Items per page"));
    controls->addWidget(new QLabel(tr("Items per page"), this));
    controls->addWidget(pageSize_);
    connect(pageSize_, &QComboBox::activated, this, [this](int index) {
        if (app_ && !app_->config()->setLibraryPageSize(pageSize_->itemData(index).toInt())) {
            syncPageSize();
            emit statusMessage(tr("Could not save the torrent library page size."), 5000);
        }
    });
    pageStatus_ = new QLabel(this);
    controls->addWidget(pageStatus_);
    previous_ = new QPushButton(tr("Previous"), this);
    next_ = new QPushButton(tr("Next"), this);
    pageNumber_ = new QSpinBox(this);
    pageNumber_->setObjectName(QStringLiteral("libraryPageNumber"));
    pageNumber_->setAccessibleName(tr("Page number"));
    pageNumber_->setRange(1, 1);
    pageNumber_->setKeyboardTracking(false);
    pageNumber_->setEnabled(false);
    previous_->setEnabled(false);
    next_->setEnabled(false);
    controls->addWidget(previous_);
    controls->addWidget(pageNumber_);
    controls->addWidget(next_);
    mainLayout_->insertLayout(0, controls);

    connect(previous_, &QPushButton::clicked, this, [this] { loadPage(currentPage_ - 1); });
    connect(next_, &QPushButton::clicked, this, [this] { loadPage(currentPage_ + 1); });
    connect(pageNumber_, &QSpinBox::valueChanged, this, [this](int page) {
        if (page != currentPage_)
            loadPage(page);
    });
}

void TorrentLibraryWidget::onApplicationSet()
{
    if (!app_)
        return;
    syncPageSize();
    connect(app_->config(), &rats::app::ConfigStore::configChanged, this, [this](const QStringList& keys) {
        if (app_ && keys.contains(QStringLiteral("libraryPageSize"))) {
            syncPageSize();
            refresh();
        }
    });
    if (isVisible())
        refresh();
}

void TorrentLibraryWidget::syncPageSize()
{
    const QSignalBlocker block(pageSize_);
    pageSize_->clear();
    for (int count : {25, 50, 100})
        pageSize_->addItem(QString::number(count), count);
    const int configured = app_->config()->libraryPageSize();
    if (pageSize_->findData(configured) < 0)
        pageSize_->addItem(QString::number(configured), configured);
    pageSize_->setCurrentIndex(pageSize_->findData(configured));
}

void TorrentLibraryWidget::setAdultContentMode(rats::domain::AdultContentMode mode)
{
    if (adultMode_ == mode)
        return;
    adultMode_ = mode;
    refresh();
}

void TorrentLibraryWidget::showEvent(QShowEvent* event)
{
    TorrentTableWidget::showEvent(event);
    loadPage(currentPage_);
}

void TorrentLibraryWidget::refresh()
{
    loadPage(1);
}

void TorrentLibraryWidget::loadPage(int requestedPage, const QString& selectedHash)
{
    if (!app_)
        return;
    const auto id = ++requestId_;
    currentPage_ = requestedPage;
    {
        const QSignalBlocker block(pageNumber_);
        pageNumber_->setValue(requestedPage);
    }
    if (previous_->hasFocus() || next_->hasFocus())
        tableView_->setFocus(Qt::OtherFocusReason);
    previous_->setEnabled(false);
    next_->setEnabled(false);
    emit pageChanging();
    setTorrents({});
    pageStatus_->setText(tr("Loading..."));
    const auto complete = [this, id, selectedHash](std::optional<TorrentRepository::LibraryPage> page) {
        if (id != requestId_)
            return;
        if (!page) {
            pageStatus_->setText(tr("Could not load the library. Try Refresh."));
            return;
        }
        currentPage_ = page->page;
        {
            const QSignalBlocker block(pageNumber_);
            pageNumber_->setMaximum(page->pageCount);
            pageNumber_->setValue(currentPage_);
            pageNumber_->setSuffix(QStringLiteral(" / %1").arg(page->pageCount));
            if (page->pageCount == 1 && pageNumber_->hasFocus())
                tableView_->setFocus(Qt::OtherFocusReason);
            pageNumber_->setEnabled(page->pageCount > 1);
        }
        previous_->setEnabled(currentPage_ > 1);
        next_->setEnabled(currentPage_ < page->pageCount);
        pageStatus_->setText(page->total == 0 ? tr("No torrents") : tr("Torrents: %L1").arg(page->total));
        setTorrents(page->torrents);
        if (!selectedHash.isEmpty()) {
            for (int row = 0; row < page->torrents.size(); ++row) {
                if (page->torrents.at(row).hash == selectedHash) {
                    tableView_->setCurrentIndex(model_->index(row, 0));
                    break;
                }
            }
        }
    };
    const auto* header = tableView_->horizontalHeader();
    using Sort = TorrentRepository::LibrarySort;
    static constexpr Sort sorts[]{Sort::Name, Sort::Size, Sort::Seeders, Sort::Leechers, Sort::Added};
    static_assert(std::size(sorts) == SearchResultModel::ColumnCount);
    const int column = header->sortIndicatorSection();
    const auto sort = column < 0 ? Sort::Added : sorts[column];
    const TorrentRepository::LibraryQuery query{type_->currentData().toString(), requestedPage,
        app_->config()->libraryPageSize(), sort, header->sortIndicatorOrder() == Qt::DescendingOrder, adultMode_};
    if (!app_->search()->browseAsync(this, query, complete))
        complete(std::nullopt);
}

QMenu* TorrentLibraryWidget::buildContextMenu(const rats::domain::Torrent& torrent)
{
    auto* menu = TorrentTableWidget::buildContextMenu(torrent);
    connect(this, &TorrentLibraryWidget::pageChanging, menu, &QMenu::close);
    auto* refetch = menu->addAction(tr("Re-fetch metadata"), this, [this, torrent] { refetchMetadata(torrent); });
    refetch->setEnabled(!metadataRefreshing_);
    QVector<rats::domain::Torrent> selected;
    for (const auto& index : tableView_->selectionModel()->selectedRows())
        selected.append(model_->getTorrent(index.row()));
    menu->addSeparator();
    menu->addAction(tr("Exclude selected torrents..."), this, [this, selected] {
        QStringList hashes;
        for (const auto& item : selected) {
            if (torrentVisible(item))
                hashes.append(item.hash);
        }
        confirmExclusion(this, app_->torrents(), hashes);
    });
    return menu;
}

void TorrentLibraryWidget::refetchMetadata(const rats::domain::Torrent& torrent)
{
    using Engine = rats::net::TorrentEngine;
    if (metadataRefreshing_ || !torrentVisible(torrent))
        return;
    metadataRefreshing_ = true;
    emit statusMessage(tr("Re-fetching torrent metadata…"), 0);
    const QPointer<TorrentLibraryWidget> self(this);
    const auto finish = [this, hash = torrent.hash](bool saved) {
        metadataRefreshing_ = false;
        emit statusMessage(saved ? tr("Torrent metadata refreshed.") : tr("Could not refresh torrent metadata."), 5000);
        if (saved) {
            loadPage(currentPage_, selectedTorrent().hash == hash ? hash : QString());
            emit metadataRefreshed();
        }
    };
    const auto callback = [self, finish, hash = torrent.hash](Engine::MetadataStatus status, rats::domain::Torrent metadata) {
        QMetaObject::invokeMethod(qApp, [self, finish, hash, status, metadata = std::move(metadata)]() mutable {
            if (!self)
                return;
            if (status != Engine::MetadataStatus::Ready || metadata.hash != hash
                || !self->app_->search()->refreshMetadataAsync(self, std::move(metadata), finish))
                finish(false);
        }, Qt::QueuedConnection);
    };
    auto* engine = app_->engine();
    if (!engine || !engine->fetchMagnetMetadata({torrent.hash, {}, false}, std::make_shared<std::atomic_bool>(false), callback))
        finish(false);
}

bool TorrentLibraryWidget::torrentVisible(const rats::domain::Torrent& torrent) const
{
    return TorrentTableWidget::torrentVisible(torrent) && rats::domain::allowsAdultContentMode(adultMode_, torrent.contentCategory);
}

void TorrentLibraryWidget::confirmExclusion(QWidget* parent, TorrentRepository* repository, const QStringList& hashes)
{
    if (hashes.isEmpty())
        return;
    if (QMessageBox::question(parent, tr("Exclude torrents"),
            tr("Exclude %n selected torrent(s) from this library and search results?", nullptr, hashes.size()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (!repository->setExcluded(hashes, true))
        QMessageBox::warning(parent, tr("Exclude torrents"), tr("Could not save the exclusion list."));
}

void TorrentLibraryWidget::manageExclusions(QWidget* parent, TorrentRepository* repository)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Excluded torrents"));
    dialog.resize(500, 380);
    auto* layout = new QVBoxLayout(&dialog);
    auto* search = new QLineEdit(&dialog);
    search->setPlaceholderText(tr("Find by Info Hash"));
    layout->addWidget(search);
    auto* list = new QListWidget(&dialog);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    layout->addWidget(list);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* restore = buttons->addButton(tr("Restore selected"), QDialogButtonBox::ActionRole);
    restore->setEnabled(false);
    layout->addWidget(buttons);
    const auto populate = [=] {
        list->clear();
        const auto filter = search->text().trimmed();
        for (const auto& hash : repository->excludedHashes()) {
            if (hash.contains(filter, Qt::CaseInsensitive))
                list->addItem(hash);
        }
    };
    connect(search, &QLineEdit::textChanged, &dialog, populate);
    connect(list, &QListWidget::itemSelectionChanged, &dialog, [=] { restore->setEnabled(!list->selectedItems().isEmpty()); });
    connect(restore, &QPushButton::clicked, &dialog, [&] {
        QStringList hashes;
        for (const auto* item : list->selectedItems())
            hashes.append(item->text());
        if (repository->setExcluded(hashes, false))
            populate();
        else
            QMessageBox::warning(&dialog, tr("Excluded torrents"), tr("Could not save the exclusion list."));
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    populate();
    dialog.exec();
}
