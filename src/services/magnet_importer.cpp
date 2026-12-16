#include "services/magnet_importer.h"

#include "data/torrent_repository.h"
#include "services/indexing_service.h"

#include <QHash>
#include <QScopeGuard>
#include <mutex>

namespace rats::service {
using Status = TorrentImportItem::Status;

struct MagnetImporter::Gate {
    std::mutex mutex;
    MagnetImporter* owner = nullptr;
};

struct MagnetImporter::Group {
    Engine::Magnet magnet;
    QStringList links;
};

struct MagnetImporter::Job {
    Engine::MetadataCancel cancel = std::make_shared<std::atomic_bool>(false);
    QVector<Group> groups;
    qsizetype next = 0;
    int active = 1; // the initial parsing job
};

MagnetImporter::MagnetImporter(data::TorrentRepository* repository, IndexingService* indexing, FetchMetadata fetch)
    : repository_(repository), indexing_(indexing), fetch_(std::move(fetch)), gate_(std::make_shared<Gate>())
{
    gate_->owner = this;
    pool_.setMaxThreadCount(1);
}

MagnetImporter::~MagnetImporter()
{
    {
        std::lock_guard lock(gate_->mutex);
        gate_->owner = nullptr;
    }
    stop();
}

bool MagnetImporter::start(QStringList links)
{
    if (job_ || links.isEmpty())
        return false;
    auto job = job_ = std::make_shared<Job>();
    pool_.start([this, job, links = std::move(links)] {
        QVector<Group> groups;
        QVector<TorrentImportItem> invalid;
        QHash<QString, qsizetype> groupedByHash;
        for (const auto& line : links) {
            if (job->cancel->load())
                break;
            const auto link = line.trimmed();
            if (link.isEmpty())
                continue;
            auto magnet = Engine::parseMagnet(link);
            if (magnet.hash.isEmpty()) {
                invalid.append({link, Status::ParseFailed, magnet.v2Only ? tr("BitTorrent v2-only links are not supported.")
                    : tr("Enter a magnet link with a valid BitTorrent v1 info hash.")});
                continue;
            }
            const auto pos = groupedByHash.constFind(magnet.hash);
            if (pos == groupedByHash.cend()) {
                groupedByHash.insert(magnet.hash, groups.size());
                groups.append({std::move(magnet), {link}});
                continue;
            }
            auto& group = groups[*pos];
            group.links.append(link);
            for (const auto& tracker : magnet.trackers) {
                if (group.magnet.trackers.size() == Engine::MaximumMagnetTrackers)
                    break;
                if (!group.magnet.trackers.contains(tracker))
                    group.magnet.trackers.append(tracker);
            }
        }
        QMetaObject::invokeMethod(this, [this, job, groups = std::move(groups), invalid = std::move(invalid)]() mutable {
            if (job_ != job)
                return;
            job->groups = std::move(groups);
            if (!job->cancel->load() && !invalid.isEmpty())
                emit itemsReady(invalid);
            --job->active;
            pump(job);
        }, Qt::QueuedConnection);
    });
    return true;
}

void MagnetImporter::cancel()
{
    if (job_)
        job_->cancel->store(true);
}

void MagnetImporter::stop()
{
    cancel();
    job_.reset();
    pool_.clear();
    pool_.waitForDone();
}

void MagnetImporter::pump(const std::shared_ptr<Job>& job)
{
    if (job_ != job)
        return;
    constexpr int concurrentLookups = 4;
    const bool cancelled = job->cancel->load();
    while (!cancelled && job->active < concurrentLookups && job->next < job->groups.size()) {
        ++job->active;
        checkLocal(job, std::move(job->groups[job->next++]));
    }
    if (job->active == 0 && (cancelled || job->next == job->groups.size())) {
        job_.reset();
        emit finished(cancelled);
    }
}

void MagnetImporter::checkLocal(const std::shared_ptr<Job>& job, Group group)
{
    pool_.start([this, job, group = std::move(group)]() mutable {
        const auto connection = qScopeGuard([this] { repository_->closeCurrentThreadConnection(); });
        std::optional<TorrentImportItem> item;
        const auto& hash = group.magnet.hash;
        if (!job->cancel->load()) {
            if (repository_->isExcluded(hash)) {
                item = TorrentImportItem{{}, Status::Excluded};
            } else {
                const auto found = repository_->resolve(hash, true);
                if (found.failed)
                    item = TorrentImportItem{{}, Status::WriteFailed, tr("Could not check the local index."), true};
                else if (found.collided())
                    item = TorrentImportItem{{}, Status::WriteFailed, tr("This hash conflicts with another index entry.")};
                else if (found.stored) {
                    bool ok = false;
                    const auto files = repository_->filesOf(QStringList{hash}, &ok).value(hash);
                    if (!ok)
                        item = TorrentImportItem{{}, Status::WriteFailed, tr("Could not check the local file list."), true};
                    else if (!files.isEmpty() && files.size() >= found.stored->files)
                        item = TorrentImportItem{{}, Status::Existing, {}, false, *found.stored};
                }
            }
        }
        QMetaObject::invokeMethod(this, [this, job, group = std::move(group), item = std::move(item)]() mutable {
            if (job_ != job)
                return;
            if (job->cancel->load() || item)
                complete(job, group, std::move(item));
            else
                fetch(job, std::move(group));
        }, Qt::QueuedConnection);
    });
}

void MagnetImporter::fetch(const std::shared_ptr<Job>& job, Group group)
{
    if (repository_->isExcluded(group.magnet.hash)) {
        complete(job, group, TorrentImportItem{{}, Status::Excluded});
        return;
    }
    if (!fetch_(group.magnet, job->cancel,
            [gate = gate_, job, group](Engine::MetadataStatus status, domain::Torrent torrent) mutable {
                std::lock_guard lock(gate->mutex);
                auto* self = gate->owner;
                if (!self)
                    return;
                QMetaObject::invokeMethod(self, [self, job, group = std::move(group), status, torrent = std::move(torrent)]() mutable {
                    if (self->job_ != job)
                        return;
                    if (job->cancel->load() || status == Engine::MetadataStatus::Cancelled) {
                        self->complete(job, group);
                    } else if (status == Engine::MetadataStatus::Timeout) {
                        self->complete(job, group, TorrentImportItem{{}, Status::Timeout, tr("Timed out waiting for torrent metadata."), true});
                    } else if (status != Engine::MetadataStatus::Ready || !torrent.isValid() || torrent.hash != group.magnet.hash
                            || torrent.name.isEmpty() || torrent.fileList.isEmpty() || torrent.fileList.size() != torrent.files) {
                        self->complete(job, group, TorrentImportItem{{}, Status::MetadataFailed, tr("Could not retrieve and verify torrent metadata."), true});
                    } else {
                        self->index(job, std::move(group), std::move(torrent));
                    }
                }, Qt::QueuedConnection);
            })) {
        complete(job, group, TorrentImportItem{{}, Status::NetworkUnavailable, tr("BitTorrent networking is unavailable."), true});
    }
}

void MagnetImporter::index(const std::shared_ptr<Job>& job, Group group, domain::Torrent torrent)
{
    pool_.start([this, job, group = std::move(group), torrent = std::move(torrent)]() mutable {
        const auto connection = qScopeGuard([this] { repository_->closeCurrentThreadConnection(); });
        std::optional<TorrentImportItem> item;
        {
            data::TorrentRepository::WriteGuard write(repository_);
            if (!job->cancel->load()) {
                const auto result = indexing_->insertBatch({std::move(torrent)});
                const auto indexed = result.items.value(0);
                using Outcome = IndexingService::Outcome;
                item = TorrentImportItem{{}, Status::WriteFailed, indexed.error, indexed.retryable};
                if (indexed.outcome == Outcome::Inserted || indexed.outcome == Outcome::Merged) {
                    item->status = indexed.outcome == Outcome::Inserted ? Status::Added : Status::Existing;
                    item->torrent = indexed.torrent;
                    item->torrent.fileList.clear();
                } else if (indexed.outcome == Outcome::Rejected) {
                    item->status = indexed.stage == QLatin1String("exclusion") ? Status::Excluded : Status::Rejected;
                    item->retryable = false;
                } else {
                    item->retryable = indexed.outcome == Outcome::Failed && indexed.retryable;
                }
            }
        }
        QMetaObject::invokeMethod(this, [this, job, group = std::move(group), item = std::move(item)]() mutable {
            if (job_ == job)
                complete(job, group, std::move(item), true);
        }, Qt::QueuedConnection);
    });
}

void MagnetImporter::complete(const std::shared_ptr<Job>& job, const Group& group, std::optional<TorrentImportItem> item,
    bool writeCompleted)
{
    if (item && (writeCompleted || !job->cancel->load())) {
        if (repository_->isExcluded(group.magnet.hash))
            item = TorrentImportItem{{}, Status::Excluded};
        QVector<TorrentImportItem> results;
        for (const auto& link : group.links) {
            if (!results.isEmpty() && (item->status == Status::Added || item->status == Status::Existing))
                results.append({link, Status::Duplicate, tr("Another line in this batch has the same info hash.")});
            else {
                item->source = link;
                results.append(*item);
            }
        }
        emit itemsReady(results);
    }
    --job->active;
    pump(job);
}

}
