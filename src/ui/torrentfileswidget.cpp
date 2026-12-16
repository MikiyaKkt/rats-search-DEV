#include "torrentfileswidget.h"

#include "app/application.h"
#include "format.h"
#include "services/download_service.h"
#include "taskdownloaddialog.h"

#include <QAbstractItemModel>
#include <QCoreApplication>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QTreeView>
#include <QVBoxLayout>
#include <algorithm>

using rats::domain::File;

static QString fileTypeIcon(const QString& filename);

namespace {

struct FileNode {
    QString name;
    int parent = 0;
    int file = -1;
    int row = 0;
    qint64 size = 0;
    QList<int> children;
};

struct FileTree {
    QVector<FileNode> nodes{FileNode{}};
    qint64 size = 0;
};

std::shared_ptr<FileTree> buildTree(const QVector<File>& files, const std::atomic_bool& cancelled)
{
    auto tree = std::make_shared<FileTree>();
    auto& nodes = tree->nodes;
    nodes.reserve(files.size() + 1);
    QHash<QPair<int, QString>, int> folders;
    for (int fileIndex = 0; fileIndex < files.size(); ++fileIndex) {
        if (cancelled.load(std::memory_order_relaxed))
            return {};
        const auto& file = files.at(fileIndex);
        const auto parts = file.path.split(u'/', Qt::SkipEmptyParts);
        tree->size += file.size;
        if (parts.isEmpty())
            continue;
        int parent = 0;
        for (qsizetype depth = 0; depth + 1 < parts.size(); ++depth) {
            const auto key = qMakePair(parent, parts.at(depth));
            auto folder = folders.constFind(key);
            if (folder == folders.cend()) {
                const int id = static_cast<int>(nodes.size());
                nodes[parent].children.append(id);
                nodes.append({parts.at(depth), parent});
                folders.insert(key, id);
                parent = id;
            } else {
                parent = folder.value();
            }
            nodes[parent].size += file.size;
        }
        nodes[parent].children.append(static_cast<int>(nodes.size()));
        nodes.append({parts.last(), parent, fileIndex, 0, file.size});
    }

    for (auto& node : nodes) {
        if (cancelled.load(std::memory_order_relaxed))
            return {};
        std::sort(node.children.begin(), node.children.end(), [&](int a, int b) {
            const auto& left = nodes.at(a);
            const auto& right = nodes.at(b);
            if ((left.file < 0) != (right.file < 0))
                return left.file < 0;
            const int byName = left.name.compare(right.name, Qt::CaseInsensitive);
            return byName != 0 ? byName < 0 : a < b;
        });
        for (int row = 0; row < node.children.size(); ++row)
            nodes[node.children.at(row)].row = row;
    }
    return tree;
}

} // namespace

class TorrentFileTreeModel final : public QAbstractItemModel {
    Q_DECLARE_TR_FUNCTIONS(TorrentFilesWidget)

public:
    using QAbstractItemModel::QAbstractItemModel;

    void setTree(std::shared_ptr<const FileTree> tree)
    {
        beginResetModel();
        tree_ = std::move(tree);
        visibleRows_.clear();
        endResetModel();
    }

    QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override
    {
        if (!hasIndex(row, column, parent))
            return {};
        return createIndex(row, column, static_cast<quintptr>(node(parent).children.at(row)));
    }

    QModelIndex parent(const QModelIndex& index) const override
    {
        if (!index.isValid())
            return {};
        const int id = node(index).parent;
        return id == 0 ? QModelIndex() : createIndex(tree_->nodes.at(id).row, 0, static_cast<quintptr>(id));
    }

    int columnCount(const QModelIndex& = {}) const override { return 3; }

    int rowCount(const QModelIndex& parent = {}) const override
    {
        if (!tree_ || parent.column() > 0)
            return 0;
        return visibleRows_.value(parent.internalId(), qMin(batchSize, static_cast<int>(node(parent).children.size())));
    }

    bool canFetchMore(const QModelIndex& parent) const override
    {
        return tree_ && parent.column() <= 0 && rowCount(parent) < node(parent).children.size();
    }

    void fetchMore(const QModelIndex& parent) override
    {
        if (!canFetchMore(parent))
            return;
        const int first = rowCount(parent);
        const int last = qMin(first + batchSize, static_cast<int>(node(parent).children.size())) - 1;
        beginInsertRows(parent, first, last);
        visibleRows_.insert(parent.internalId(), last + 1);
        endInsertRows();
    }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid())
            return {};
        const auto& item = node(index);
        if (role == Qt::DisplayRole) {
            if (index.column() == 0)
                return (item.file < 0 ? QString::fromUtf8("📁") : fileTypeIcon(item.name)) + u' ' + item.name;
            if (index.column() == 1)
                return rats::ui::formatSize(item.size);
            if (index.column() == 2 && item.file >= 0)
                return tr("Preview");
        }
        if (index.column() == 0 && role == Qt::ToolTipRole)
            return item.name;
        if (index.column() == 0 && role == Qt::UserRole && item.file >= 0)
            return item.file;
        if (index.column() == 1 && role == Qt::TextAlignmentRole)
            return int(Qt::AlignRight | Qt::AlignVCenter);
        return {};
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return tr("Name");
        case 1: return tr("Size");
        case 2: return tr("Download");
        default: return {};
        }
    }

private:
    const FileNode& node(const QModelIndex& index) const
    {
        return tree_->nodes.at(index.internalId());
    }

    static constexpr int batchSize = 256;
    std::shared_ptr<const FileTree> tree_;
    QHash<quintptr, int> visibleRows_;
};

TorrentFilesWidget::TorrentFilesWidget(QWidget* parent) : QWidget(parent)
{
    buildPool_.setMaxThreadCount(1);
    setupUi();
}

TorrentFilesWidget::~TorrentFilesWidget()
{
    cancelBuild();
    buildPool_.waitForDone();
}

void TorrentFilesWidget::setupUi()
{
    setObjectName("torrentFilesWidget");

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(8, 4, 8, 4);
    mainLayout->setSpacing(4);

    auto* headerLayout = new QHBoxLayout();
    headerLayout->setSpacing(12);
    titleLabel_ = new QLabel(tr("📁 Files"), this);
    titleLabel_->setObjectName("filesWidgetTitle");
    headerLayout->addWidget(titleLabel_);
    infoLabel_ = new QLabel(this);
    infoLabel_->setObjectName("filesWidgetInfo");
    headerLayout->addWidget(infoLabel_);
    headerLayout->addStretch();
    auto* settings = new QPushButton(tr("Choose download files"), this);
    headerLayout->addWidget(settings);
    connect(settings, &QPushButton::clicked, this, [this] {
        if (app_ && app_->downloads() && app_->downloads()->isDownloading(currentHash_)) {
            TaskDownloadDialog dialog(app_->downloads(), currentHash_, this);
            dialog.exec();
        }
    });
    mainLayout->addLayout(headerLayout);

    filesTree_ = new QTreeView(this);
    filesTree_->setObjectName("filesTreeBottom");
    model_ = new TorrentFileTreeModel(filesTree_);
    filesTree_->setModel(model_);
    filesTree_->setAlternatingRowColors(true);
    filesTree_->setUniformRowHeights(true);
    filesTree_->header()->setStretchLastSection(false);
    filesTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    filesTree_->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    filesTree_->header()->setSectionResizeMode(2, QHeaderView::Fixed);
    filesTree_->setColumnWidth(1, 100);
    filesTree_->setColumnWidth(2, 70);
    mainLayout->addWidget(filesTree_, 1);

    clear();
}

void TorrentFilesWidget::setFiles(const QString& hash, const QString&, const QVector<File>& files)
{
    cancelBuild();
    currentHash_ = hash;
    fileCount_ = files.size();
    hasStatus_ = false;
    model_->setTree({});
    if (files.isEmpty()) {
        infoLabel_->setText(tr("No files"));
        return;
    }

    infoLabel_->setText(tr("Preparing file list…"));
    const auto cancellation = buildCancellation_ = std::make_shared<std::atomic_bool>(false);
    const QPointer<TorrentFilesWidget> self(this);
    auto* application = QCoreApplication::instance();
    buildPool_.start([self, application, cancellation, files] {
        auto tree = buildTree(files, *cancellation);
        if (!tree)
            return;
        QMetaObject::invokeMethod(application, [self, cancellation, tree = std::move(tree)] {
            if (!self || self->buildCancellation_ != cancellation)
                return;
            self->model_->setTree(tree);
            if (!self->hasStatus_)
                self->infoLabel_->setText(self->tr("%n file(s) • %1", nullptr, self->fileCount_).arg(rats::ui::formatSize(tree->size)));
            if (self->model_->rowCount() == 1)
                self->filesTree_->expand(self->model_->index(0, 0));
        }, Qt::QueuedConnection);
    });
    show();
}

void TorrentFilesWidget::setTorrent(const rats::domain::Torrent& torrent)
{
    setFiles(torrent.hash, torrent.name, torrent.fileList);
}

bool TorrentFilesWidget::hasFiles() const
{
    return fileCount_ > 0;
}

void TorrentFilesWidget::setStatus(const QString& text)
{
    hasStatus_ = true;
    infoLabel_->setText(text);
}

void TorrentFilesWidget::clear()
{
    cancelBuild();
    fileCount_ = 0;
    currentHash_.clear();
    hasStatus_ = false;
    model_->setTree({});
    infoLabel_->setText(tr("Select a torrent to view files"));
}

void TorrentFilesWidget::cancelBuild()
{
    if (buildCancellation_) {
        buildCancellation_->store(true, std::memory_order_relaxed);
        buildCancellation_.reset();
    }
    buildPool_.clear();
}

static QString fileTypeIcon(const QString& filename)
{
    QString ext = filename.section('.', -1).toLower();

    // Video extensions
    static const QSet<QString> videoExts = { "mkv", "mp4", "avi", "mov", "wmv", "flv", "webm", "m4v", "mpg", "mpeg",
        "3gp", "ts", "m2ts", "vob", "divx", "rmvb", "asf" };

    // Audio extensions
    static const QSet<QString> audioExts = { "mp3", "flac", "wav", "aac", "ogg", "wma", "m4a", "opus", "ape", "ac3" };

    // Image extensions
    static const QSet<QString> imageExts = { "jpg", "jpeg", "png", "gif", "bmp", "webp", "tiff", "svg", "ico", "psd" };

    // Book/document extensions
    static const QSet<QString> bookExts = { "pdf", "epub", "mobi", "djvu", "fb2", "doc", "docx", "txt", "rtf", "chm" };

    // Archive extensions
    static const QSet<QString> archiveExts = { "zip", "rar", "7z", "tar", "gz", "bz2", "xz", "iso" };

    // Application extensions
    static const QSet<QString> appExts = { "exe", "msi", "dmg", "apk", "deb", "rpm", "app" };

    if (videoExts.contains(ext))
        return "🎬";
    if (audioExts.contains(ext))
        return "🎵";
    if (imageExts.contains(ext))
        return "🖼️";
    if (bookExts.contains(ext))
        return "📚";
    if (archiveExts.contains(ext))
        return "📦";
    if (appExts.contains(ext))
        return "💿";

    return "📄"; // Default file icon
}
