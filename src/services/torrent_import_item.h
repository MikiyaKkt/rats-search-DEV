#ifndef RATS_SERVICES_TORRENT_IMPORT_ITEM_H
#define RATS_SERVICES_TORRENT_IMPORT_ITEM_H

#include "domain/torrent.h"

namespace rats::service {

struct TorrentImportItem {
    enum class Status {
        Added, Existing, Excluded, Rejected, ParseFailed, WriteFailed, ScanFailed,
        Duplicate, NetworkUnavailable, Timeout, MetadataFailed, Count
    };

    QString source;
    Status status = Status::ParseFailed;
    QString message;
    bool retryable = false;
    domain::Torrent torrent;
};

}

#endif
