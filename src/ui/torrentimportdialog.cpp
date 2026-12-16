#include "torrentimportdialog.h"

#include "app/application.h"
#include "app/favorites_store.h"
#include "data/torrent_repository.h"
#include "services/magnet_importer.h"
#include "services/torrent_file_importer.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTableView>
#include <QVBoxLayout>
#include <array>

using rats::service::TorrentFileImporter;
using rats::service::MagnetImporter;
using rats::service::TorrentImportItem;
using Status = TorrentImportItem::Status;

class TorrentImportResults : public QAbstractTableModel {
    Q_DECLARE_TR_FUNCTIONS(TorrentImportDialog)

public:
    TorrentImportResults(bool magnets, QObject* parent) : QAbstractTableModel(parent), magnets_(magnets) {}

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : rows_.size(); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : 3; }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return magnets_ ? tr("Magnet link") : tr("File or folder");
        case 1: return tr("Result");
        case 2: return tr("Details");
        }
        return {};
    }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || (role != Qt::DisplayRole && role != Qt::ToolTipRole))
            return {};
        const auto& row = rows_.at(index.row());
        switch (index.column()) {
        case 0: return magnets_ ? row.path : QDir::toNativeSeparators(row.path);
        case 1: return statusName(row.status);
        case 2: return row.message;
        }
        return {};
    }

    void append(const QVector<TorrentImportItem>& items)
    {
        beginInsertRows({}, rows_.size(), rows_.size() + items.size() - 1);
        for (const auto& item : items) {
            rows_.append({item.source, item.status, item.message.isEmpty() ? item.torrent.name : item.message, item.retryable});
            ++counts_[static_cast<size_t>(item.status)];
            retryable_ += item.retryable;
        }
        endInsertRows();
    }

    QStringList retryPaths()
    {
        QStringList paths;
        beginResetModel();
        rows_.removeIf([&](const Row& row) {
            if (!row.retryable)
                return false;
            paths.append(row.path);
            --counts_[static_cast<size_t>(row.status)];
            return true;
        });
        retryable_ = 0;
        endResetModel();
        return paths;
    }

    bool hasRetryable() const { return retryable_ > 0; }
    int count(Status status) const { return counts_[static_cast<size_t>(status)]; }

    void clear()
    {
        beginResetModel();
        rows_.clear();
        counts_.fill(0);
        retryable_ = 0;
        endResetModel();
    }

private:
    struct Row {
        QString path;
        Status status;
        QString message;
        bool retryable;
    };

    QString statusName(Status status) const
    {
        switch (status) {
        case Status::Added: return tr("Added");
        case Status::Existing: return tr("Already in library");
        case Status::Excluded: return tr("Excluded");
        case Status::Rejected: return tr("Rejected by import filters");
        case Status::ParseFailed: return magnets_ ? tr("Invalid magnet link") : tr("File read or parse failed");
        case Status::WriteFailed: return tr("Index write failed");
        case Status::ScanFailed: return tr("Folder scan skipped or failed");
        case Status::Duplicate: return tr("Duplicate link");
        case Status::NetworkUnavailable: return tr("Network unavailable");
        case Status::Timeout: return tr("Metadata timeout");
        case Status::MetadataFailed: return tr("Metadata retrieval or verification failed");
        case Status::Count: break;
        }
        return {};
    }

    QVector<Row> rows_;
    std::array<int, static_cast<size_t>(Status::Count)> counts_{};
    int retryable_ = 0;
    bool magnets_;
};

TorrentImportDialog::TorrentImportDialog(rats::app::Application* app, QStringList paths, bool includesDirectory,
    QWidget* parent)
    : QDialog(parent), app_(app), paths_(std::move(paths))
{
    setup(includesDirectory);
}

TorrentImportDialog::TorrentImportDialog(rats::app::Application* app, QWidget* parent)
    : QDialog(parent), app_(app), magnets_(true)
{
    setup(false);
}

void TorrentImportDialog::setup(bool includesDirectory)
{
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(magnets_ ? tr("Import magnet links") : tr("Import torrent files"));
    resize(850, 440);

    auto* layout = new QVBoxLayout(this);
    status_ = new QLabel(this);
    if (magnets_) {
        links_ = new QPlainTextEdit(this);
        links_->setAccessibleName(tr("Magnet links"));
        links_->setPlaceholderText(tr("Paste one magnet link per line"));
        links_->setMaximumHeight(136);
        layout->addWidget(links_);
    } else {
        status_->setText(tr("%n selected file or folder(s)", nullptr, paths_.size()));
    }
    layout->addWidget(status_);
    recursive_ = new QCheckBox(tr("Include subfolders"), this);
    recursive_->setVisible(includesDirectory);
    layout->addWidget(recursive_);
    favorites_ = new QCheckBox(tr("Also add to Favorites"), this);
    favorites_->setChecked(!magnets_);
    layout->addWidget(favorites_);
    progress_ = new QProgressBar(this);
    progress_->setRange(0, 0);
    progress_->hide();
    layout->addWidget(progress_);
    summary_ = new QLabel(this);
    summary_->setWordWrap(true);
    layout->addWidget(summary_);

    auto* table = new QTableView(this);
    results_ = new TorrentImportResults(magnets_, table);
    table->setModel(results_);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table->setColumnWidth(1, 195);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(table, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    cancel_ = buttons->addButton(tr("Cancel import"), QDialogButtonBox::ActionRole);
    retry_ = buttons->addButton(tr("Retry failed items"), QDialogButtonBox::ActionRole);
    start_ = buttons->addButton(tr("Import"), QDialogButtonBox::ActionRole);
    start_->setDefault(true);
    cancel_->setEnabled(false);
    retry_->setEnabled(false);
    if (links_) {
        start_->setEnabled(false);
        connect(links_, &QPlainTextEdit::textChanged, this, [this] {
            start_->setEnabled(!running_ && !links_->toPlainText().trimmed().isEmpty());
        });
    }
    connect(start_, &QPushButton::clicked, this, [this] {
        if (links_)
            results_->clear();
        start(links_ ? links_->toPlainText().split(u'\n', Qt::SkipEmptyParts) : paths_);
    });
    connect(cancel_, &QPushButton::clicked, this, &TorrentImportDialog::requestCancel);
    connect(retry_, &QPushButton::clicked, this, [this] { start(results_->retryPaths()); });
    connect(buttons, &QDialogButtonBox::rejected, this, &TorrentImportDialog::reject);
    layout->addWidget(buttons);

    if (magnets_) {
        connect(app_->magnetImporter(), &MagnetImporter::itemsReady, this, &TorrentImportDialog::receive);
        connect(app_->magnetImporter(), &MagnetImporter::finished, this, &TorrentImportDialog::finish);
    } else {
        connect(app_->fileImporter(), &TorrentFileImporter::itemsReady, this, &TorrentImportDialog::receive);
        connect(app_->fileImporter(), &TorrentFileImporter::finished, this, &TorrentImportDialog::finish);
    }
}

void TorrentImportDialog::start(const QStringList& paths)
{
    const bool started = magnets_ ? app_->magnetImporter()->start(paths) : app_->fileImporter()->start(paths, recursive_->isChecked());
    if (!started)
        return;
    running_ = true;
    start_->setEnabled(false);
    retry_->setEnabled(false);
    recursive_->setEnabled(false);
    favorites_->setEnabled(false);
    if (links_)
        links_->setReadOnly(true);
    cancel_->setEnabled(true);
    progress_->show();
    status_->setText(magnets_ ? tr("Retrieving and indexing torrent metadata…") : tr("Scanning and importing torrent files…"));
    updateSummary();
}

void TorrentImportDialog::requestCancel()
{
    if (magnets_)
        app_->magnetImporter()->cancel();
    else
        app_->fileImporter()->cancel();
    cancel_->setEnabled(false);
    status_->setText(magnets_ ? tr("Cancelling pending metadata lookups…") : tr("Cancelling after the current write…"));
}

void TorrentImportDialog::reject()
{
    if (running_)
        requestCancel();
    else
        QDialog::reject();
}

void TorrentImportDialog::receive(const QVector<TorrentImportItem>& items)
{
    if (!running_)
        return;
    results_->append(items);
    if (favorites_->isChecked()) {
        for (const auto& item : items) {
            if (item.torrent.isValid())
                toFavorite_.append(item.torrent);
        }
    }
    updateSummary();
}

void TorrentImportDialog::finish(bool cancelled)
{
    if (!running_)
        return;
    running_ = false;
    cancel_->setEnabled(false);
    retry_->setEnabled(results_->hasRetryable());
    if (links_) {
        links_->setReadOnly(false);
        favorites_->setEnabled(true);
        start_->setEnabled(!links_->toPlainText().trimmed().isEmpty());
    }
    progress_->hide();
    QString message = cancelled ? tr("Import cancelled. Completed items were kept.")
        : results_->rowCount() == 0 ? (magnets_ ? tr("No magnet links found.") : tr("No torrent files found.")) : tr("Import complete.");
    if (!toFavorite_.isEmpty()) {
        auto* favorites = app_->favorites();
        QSet<QString> seen;
        toFavorite_.removeIf([&](const auto& torrent) {
            if (favorites->isFavorite(torrent.hash) || app_->torrents()->isExcluded(torrent.hash) || seen.contains(torrent.hash))
                return true;
            seen.insert(torrent.hash);
            return false;
        });
        if (!toFavorite_.isEmpty() && favorites->addMany(toFavorite_) != toFavorite_.size())
            message += QLatin1Char(' ') + tr("Could not save Favorites.");
        toFavorite_.clear();
    }
    status_->setText(message);
}

void TorrentImportDialog::updateSummary()
{
    const auto failed = results_->count(Status::ParseFailed) + results_->count(Status::WriteFailed) + results_->count(Status::ScanFailed)
        + results_->count(Status::NetworkUnavailable) + results_->count(Status::Timeout) + results_->count(Status::MetadataFailed);
    const auto summary = magnets_
        ? tr("Processed %1 · Added %2 · Already in library %3 · Excluded %4 · Rejected %5 · Failed %6 · Duplicates %7")
            .arg(results_->rowCount()).arg(results_->count(Status::Added)).arg(results_->count(Status::Existing))
            .arg(results_->count(Status::Excluded)).arg(results_->count(Status::Rejected)).arg(failed).arg(results_->count(Status::Duplicate))
        : tr("Processed %1 · Added %2 · Already in library %3 · Excluded %4 · Rejected %5 · Failed %6")
        .arg(results_->rowCount()).arg(results_->count(Status::Added)).arg(results_->count(Status::Existing))
        .arg(results_->count(Status::Excluded)).arg(results_->count(Status::Rejected)).arg(failed);
    summary_->setText(summary);
}
