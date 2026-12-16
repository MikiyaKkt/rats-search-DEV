#ifndef RATS_SERVICES_MAGNET_IMPORTER_H
#define RATS_SERVICES_MAGNET_IMPORTER_H

#include "net/torrent_engine.h"
#include "services/torrent_import_item.h"

#include <QObject>
#include <QThreadPool>

namespace rats::data { class TorrentRepository; }

namespace rats::service {
class IndexingService;

class MagnetImporter : public QObject {
    Q_OBJECT

public:
    using Engine = net::TorrentEngine;
    using FetchMetadata = std::function<bool(const Engine::Magnet&, const Engine::MetadataCancel&, Engine::MetadataCallback)>;

    MagnetImporter(data::TorrentRepository* repository, IndexingService* indexing, FetchMetadata fetch);
    ~MagnetImporter() override;

    bool start(QStringList links);
    bool busy() const { return static_cast<bool>(job_); }
    void cancel();
    void stop();

signals:
    void itemsReady(const QVector<TorrentImportItem>& items);
    void finished(bool cancelled);

private:
    struct Gate;
    struct Group;
    struct Job;

    void pump(const std::shared_ptr<Job>& job);
    void checkLocal(const std::shared_ptr<Job>& job, Group group);
    void fetch(const std::shared_ptr<Job>& job, Group group);
    void index(const std::shared_ptr<Job>& job, Group group, domain::Torrent torrent);
    void complete(const std::shared_ptr<Job>& job, const Group& group, std::optional<TorrentImportItem> item = {},
        bool writeCompleted = false);

    data::TorrentRepository* repository_;
    IndexingService* indexing_;
    FetchMetadata fetch_;
    QThreadPool pool_;
    std::shared_ptr<Gate> gate_;
    std::shared_ptr<Job> job_;
};
}

#endif
