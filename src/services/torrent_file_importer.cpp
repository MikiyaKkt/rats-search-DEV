#include "services/torrent_file_importer.h"

#include "common/infohash.h"
#include "data/torrent_repository.h"
#include "net/torrent_engine.h"
#include "services/database_worker.h"
#include "services/indexing_service.h"

#include <QDirIterator>
#include <QFileInfo>
#include <QScopeGuard>
#include <vector>

namespace rats::service {

struct TorrentFileImporter::Job {
    Job(QStringList paths, bool recurse) : sources(std::move(paths)), recursive(recurse) {}

    QStringList sources;
    bool recursive;
    qsizetype nextSource = 0;
    std::vector<std::unique_ptr<QDirIterator>> directories;
    CancelToken cancel;
    bool exhausted = false;
};

TorrentFileImporter::TorrentFileImporter(const net::TorrentEngine* engine, IndexingService* indexing,
    data::TorrentRepository* repository)
    : engine_(engine), indexing_(indexing), repository_(repository)
{
    pool_.setMaxThreadCount(1);
}

TorrentFileImporter::~TorrentFileImporter() { stop(); }

bool TorrentFileImporter::start(QStringList sources, bool recursive)
{
    if (job_ || sources.isEmpty())
        return false;
    job_ = std::make_shared<Job>(std::move(sources), recursive);
    schedule(job_);
    return true;
}

void TorrentFileImporter::cancel()
{
    if (job_)
        job_->cancel.cancel();
}

void TorrentFileImporter::stop()
{
    cancel();
    job_.reset();
    pool_.waitForDone();
}

std::optional<domain::Torrent> TorrentFileImporter::readTorrent(const net::TorrentEngine& engine, const QString& path,
    qint64 maximumBytes, QString* error)
{
    const auto meta = engine.readTorrentFile(path, maximumBytes, error);
    if (!meta.valid || !infohash::isValid(meta.hash))
        return std::nullopt;
    domain::Torrent torrent;
    torrent.hash = infohash::normalize(meta.hash);
    torrent.name = meta.name;
    torrent.size = meta.totalSize;
    torrent.files = meta.files.size();
    torrent.added = QDateTime::currentDateTime();
    torrent.fileList.reserve(meta.files.size());
    for (const auto& file : meta.files)
        torrent.fileList.append({file.path, file.size});
    return torrent;
}

void TorrentFileImporter::schedule(const std::shared_ptr<Job>& job)
{
    pool_.start([this, job] {
        const auto connection = qScopeGuard([this] { repository_->closeCurrentThreadConnection(); });
        auto items = processBatch(*job);
        QMetaObject::invokeMethod(this, [this, job, items = std::move(items)] {
            if (job_ != job)
                return;
            if (!items.isEmpty())
                emit itemsReady(items);
            if (job_ != job)
                return;
            if (job->exhausted || job->cancel.cancelled()) {
                job_.reset();
                emit finished(job->cancel.cancelled());
            } else {
                // The next batch starts after the current results are delivered.
                schedule(job);
            }
        }, Qt::QueuedConnection);
    });
}

QVector<TorrentFileImporter::Item> TorrentFileImporter::processBatch(Job& job)
{
    constexpr int batchSize = 32;
    constexpr int scanSteps = 128;
    constexpr qint64 maximumFileBytes = 32 * 1024 * 1024;
    constexpr qint64 batchMetadataBytes = 8 * 1024 * 1024;
    QVector<Item> items;
    QVector<domain::Torrent> torrents;
    QHash<QString, QVector<qsizetype>> positionsByHash;
    qint64 metadataBytes = 0;
    for (int step = 0; step < scanSteps && items.size() < batchSize && metadataBytes < batchMetadataBytes
            && !job.cancel.cancelled(); ++step) {
        QFileInfo entry;
        const bool nested = !job.directories.empty();
        if (nested) {
            auto& directory = job.directories.back();
            if (!directory->hasNext()) {
                job.directories.pop_back();
                continue;
            }
            directory->next();
            entry = directory->fileInfo();
            if (entry.isDir() ? !job.recursive : !entry.fileName().endsWith(QLatin1String(".torrent"), Qt::CaseInsensitive))
                continue;
        } else {
            if (job.nextSource == job.sources.size()) {
                job.exhausted = true;
                break;
            }
            entry.setFile(job.sources.at(job.nextSource++));
        }

        const QString path = entry.filePath();
        if (entry.isDir()) {
            if (entry.isSymLink() || entry.isJunction()) {
                if (!nested)
                    items.append({path, Status::ScanFailed, tr("Directory links are skipped.")});
            } else if (!entry.isReadable()) {
                items.append({path, Status::ScanFailed, tr("Could not read the directory."), true});
            } else {
                job.directories.push_back(std::make_unique<QDirIterator>(path,
                    QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot));
            }
            continue;
        }

        QString error;
        auto torrent = entry.isFile() ? readTorrent(*engine_, path, maximumFileBytes, &error) : std::nullopt;
        if (!torrent) {
            items.append({path, Status::ParseFailed,
                error.isEmpty() ? tr("Could not read or parse the torrent file.") : error, true});
            continue;
        }

        auto& positions = positionsByHash[torrent->hash];
        if (positions.isEmpty()) {
            metadataBytes += sizeof(domain::Torrent) + torrent->name.size() * sizeof(QChar);
            for (const auto& file : torrent->fileList)
                metadataBytes += sizeof(domain::File) + file.path.size() * sizeof(QChar);
            torrents.append(std::move(*torrent));
        }
        positions.append(items.size());
        items.append({path, Status::WriteFailed, tr("The index did not confirm this item."), true});
    }

    if (torrents.isEmpty())
        return items;

    IndexingService::BatchResult result;
    if (!job.cancel.cancelled()) {
        data::TorrentRepository::WriteGuard write(repository_);
        if (!job.cancel.cancelled())
            result = indexing_->insertBatch(std::move(torrents));
    }
    if (result.items.isEmpty() && job.cancel.cancelled()) {
        for (const auto& positions : positionsByHash) {
            for (auto position : positions)
                items[position].source.clear();
        }
        items.removeIf([](const Item& item) { return item.source.isEmpty(); });
        return items;
    }
    using Outcome = IndexingService::Outcome;
    for (const auto& indexed : result.items) {
        bool first = true;
        for (const auto position : positionsByHash.value(indexed.hash)) {
            auto& item = items[position];
            item.message = indexed.error;
            item.retryable = false;
            switch (indexed.outcome) {
            case Outcome::Inserted:
            case Outcome::Merged:
                item.status = first && indexed.outcome == Outcome::Inserted ? Status::Added : Status::Existing;
                item.torrent = indexed.torrent;
                item.torrent.fileList.clear();
                break;
            case Outcome::Rejected:
                item.status = indexed.stage == QLatin1String("exclusion") ? Status::Excluded : Status::Rejected;
                break;
            case Outcome::Invalid:
                item.status = Status::ParseFailed;
                item.retryable = true;
                break;
            case Outcome::Collision:
            case Outcome::Failed:
            case Outcome::Duplicate:
                item.status = Status::WriteFailed;
                item.retryable = indexed.outcome == Outcome::Failed && indexed.retryable;
                break;
            }
            first = false;
        }
    }
    return items;
}

}
