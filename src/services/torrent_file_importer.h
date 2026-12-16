#ifndef RATS_SERVICES_TORRENT_FILE_IMPORTER_H
#define RATS_SERVICES_TORRENT_FILE_IMPORTER_H

#include "services/torrent_import_item.h"

#include <QObject>
#include <QStringList>
#include <QThreadPool>
#include <memory>
#include <optional>

namespace rats::data { class TorrentRepository; }
namespace rats::net { class TorrentEngine; }

namespace rats::service {
class IndexingService;

class TorrentFileImporter : public QObject {
    Q_OBJECT

public:
    using Item = TorrentImportItem;
    using Status = Item::Status;

    TorrentFileImporter(const net::TorrentEngine* engine, IndexingService* indexing, data::TorrentRepository* repository);
    ~TorrentFileImporter() override;

    bool start(QStringList sources, bool recursive);
    bool busy() const { return static_cast<bool>(job_); }
    void cancel();
    void stop();

    static std::optional<domain::Torrent> readTorrent(const net::TorrentEngine& engine, const QString& path,
        qint64 maximumBytes = -1, QString* error = nullptr);

signals:
    void itemsReady(const QVector<Item>& items);
    void finished(bool cancelled);

private:
    struct Job;
    void schedule(const std::shared_ptr<Job>& job);
    QVector<Item> processBatch(Job& job);

    const net::TorrentEngine* engine_;
    IndexingService* indexing_;
    data::TorrentRepository* repository_;
    QThreadPool pool_;
    std::shared_ptr<Job> job_;
};
}

#endif
