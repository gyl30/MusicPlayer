#include "folder_sync.h"
#include "database_manager.h"
#include <QtConcurrentRun>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <utility>
#include <unordered_set>
#include <filesystem>
#include <optional>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

namespace
{
QString identity(const QFileInfo& info)
{
#ifdef Q_OS_UNIX
    struct stat st{};
    if (::stat(QFile::encodeName(info.filePath()).constData(), &st) != 0)
        return {};
    return QString::number(st.st_dev) + ':' + QString::number(st.st_ino);
#else
    const auto created = info.birthTime();
    return created.isValid() ? QString::number(created.toMSecsSinceEpoch()) : QString();
#endif
}

bool missing(const QFileInfo& file)
{
    std::error_code error;
    return std::filesystem::symlink_status(file.filesystemFilePath(), error).type() == std::filesystem::file_type::not_found;
}

QString stamp(const QFileInfo& info)
{
    return identity(info) + ':' + QString::number(info.size()) + ':' + QString::number(info.lastModified().toMSecsSinceEpoch());
}

// 目录离线、不可读或枚举中断时，不能把不完整的结果当成删除。
std::optional<folder_state> enumerate(const QString& dir, bool recursive, QStringList& children, QFileInfoList& others)
{
    const QFileInfo parent(dir);
    if (!parent.isDir() || !parent.isReadable() || parent.isSymLink())
        return {};
    folder_state state{recursive, identity(parent), {}};
    std::error_code error;
    std::filesystem::directory_iterator it(parent.filesystemFilePath(), error);
    for (; !error && it != std::filesystem::directory_iterator(); it.increment(error))
    {
        const QFileInfo file(it->path());
        if (file.isSymLink())
            continue;
        if (recursive && file.isDir() && !file.isHidden())
            children.append(file.filePath());
        if (!file.isFile())
            continue;
        if (!file.isHidden() && QDir::match(kAudioFilePatterns, file.fileName()))
            state.files.insert(file.filePath(), stamp(file));
        else
            others.append(file);
    }
    if (error || !QFileInfo(dir).isDir() || identity(QFileInfo(dir)) != state.identity)
        return {};
    return state;
}
}    // namespace

bool folder_changes::confirmed_missing(const QString& path) const
{
    const QFileInfo file(path);
    const QFileInfo parent(file.absolutePath());
    const auto folder = folders.constFind(parent.filePath());
    return folder != folders.cend() && missing(file) && parent.isDir() && !parent.isSymLink() && parent.isReadable() &&
           identity(parent) == folder->identity;
}

static folder_changes compare_folders(const folder_snapshot& previous, const QHash<QString, qint64>& songs,
                                      const QSet<QString>& roots, const QSet<QString>& dirty, QSet<QString>& visited,
                                      offline_tracks& offline)
{
    folder_changes result;
    result.folders = previous;
    auto unavailable = songs;
    std::unordered_set<QString> recursive(roots.cbegin(), roots.cend());
    const bool full = dirty.isEmpty();
    auto dirs = dirty;
    if (full)
    {
        dirs = roots;
        for (const auto& dir : previous.keys()) dirs.insert(dir);
        for (auto it = songs.cbegin(); it != songs.cend(); ++it)
            if (QDir::isAbsolutePath(it.key())) dirs.insert(QFileInfo(it.key()).absolutePath());
    }
    auto pending = dirs.values();
    QMap<QString, QStringList> lost, found;
    while (!pending.isEmpty())
    {
        const auto dir = pending.takeLast();
        if (visited.contains(dir)) continue;
        visited.insert(dir);
        QStringList children;
        QFileInfoList others;
        auto now = enumerate(dir, previous.value(dir).recursive || recursive.count(dir) != 0, children, others);
        if (!now)
            continue;
        const auto old = previous.value(dir);
        if (!old.identity.isEmpty() && old.identity != now->identity)
            continue;
        for (const auto& child : children)
        {
            if (!full && previous.value(child).recursive && !roots.contains(dir)) continue;
            recursive.insert(child);
            pending.append(child);
        }
        result.folders.insert(dir, *now);
        for (auto it = now->files.cbegin(); it != now->files.cend(); ++it) unavailable.remove(it.key());
        QSet<QString> ignored;
        for (auto it = old.files.cbegin(); it != old.files.cend(); ++it)
        {
            if (songs.find(it.key()) == songs.end())
                continue;
            if (!now->files.contains(it.key()))
            {
                const QFileInfo file(it.key());
                if (missing(file))
                {
                    // 文件临时隐藏或改为非音频扩展名时，保留原歌单记录。
                    for (const auto& other : std::as_const(others)) ignored.insert(stamp(other));
                    others.clear();
                    if (ignored.contains(it.value())) continue;
                    result.original_ids.insert(it.key(), songs.value(it.key()));
                    lost[it.value()].append(it.key());
                    unavailable.remove(it.key());
                }
            }
            else if (it.value() != now->files.value(it.key()))
                result.modified.append(it.key());
        }
        // 单独添加文件时，首次只记录同目录其他文件，不把它们一起导入。
        if (!previous.contains(dir) && !now->recursive)
            continue;
        for (auto it = now->files.cbegin(); it != now->files.cend(); ++it)
        {
            if (old.files.contains(it.key()))
                continue;
            if (songs.find(it.key()) == songs.end())
                found[it.value()].append(it.key());
            else if (previous.contains(dir))
                result.modified.append(it.key());
        }
    }
    for (auto it = unavailable.cbegin(); it != unavailable.cend(); ++it)
    {
        const QFileInfo file(it.key());
        if (!file.isFile()) offline[file.absolutePath()].append(it.value());
    }
    for (auto& ids : offline) std::sort(ids.begin(), ids.end());
    for (auto it = lost.cbegin(); it != lost.cend(); ++it)
    {
        if (!it.key().startsWith(':') && it->size() == 1 && found.value(it.key()).size() == 1)
            result.renamed.insert(it->first(), found.take(it.key()).first());
        else
            result.removed.append(*it);
    }
    for (const auto& paths : found) result.added.append(paths);
    return result;
}

static QByteArray encode(const folder_snapshot& snapshot)
{
    QJsonObject folders;
    for (auto it = snapshot.cbegin(); it != snapshot.cend(); ++it)
    {
        QJsonObject files;
        for (auto file = it->files.cbegin(); file != it->files.cend(); ++file) files.insert(file.key(), file.value());
        folders.insert(it.key(), QJsonObject{{"recursive", it->recursive}, {"identity", it->identity}, {"files", files}});
    }
    return QJsonDocument(folders).toJson(QJsonDocument::Compact);
}

static folder_snapshot decode(const QByteArray& bytes)
{
    folder_snapshot result;
    const auto folders = QJsonDocument::fromJson(bytes).object();
    for (auto it = folders.begin(); it != folders.end(); ++it)
    {
        const auto obj = it.value().toObject();
        auto& folder = result[it.key()];
        folder.recursive = obj["recursive"].toBool();
        folder.identity = obj["identity"].toString();
        const auto files = obj["files"].toObject();
        for (auto file = files.begin(); file != files.end(); ++file) folder.files.insert(file.key(), file.value().toString());
    }
    return result;
}

folder_sync::folder_sync(database_manager* db, QObject* parent) : QObject(parent), db_(db)
{
    delay_.setSingleShot(true);
    connect(&delay_, &QTimer::timeout, this, &folder_sync::scan);
    connect(&worker_, &QFutureWatcherBase::finished, this, &folder_sync::finish);
    connect(&watcher_,
            &QFileSystemWatcher::directoryChanged,
            this,
            [this](const QString& dir)
            {
                pending_.directories.insert(dir);
                if (!pending_.full) delay_.start(350);
            });
    connect(&fallback_, &QTimer::timeout, this, [this] { request(); });
}

void folder_sync::start()
{
    fallback_.start(15 * 60 * 1000);
    request();
}

void folder_sync::include(const QString& folder)
{
    const auto path = QFileInfo(folder).canonicalFilePath();
    if (path.isEmpty()) return;
    roots_.insert(path);
    pending_.directories.insert(path);
    delay_.start(0);
}

void folder_sync::added(const QStringList& paths)
{
    if (paths.isEmpty() || pending_.full) return;
    pending_.files.append(paths);
    delay_.start(0);
}

void folder_sync::request(bool manual)
{
    pending_.manual |= manual;
    pending_.full = true;
    delay_.start(0);
}

void folder_sync::scan()
{
    if (busy_ || pending_.empty()) return;
    busy_ = true;
    worker_.setFuture(QtConcurrent::run([file = db_->database_path(), roots = roots_, request = std::exchange(pending_, {}),
                                        cached = snapshot_, encoded = encoded_, offline = unavailable_]() -> std::optional<scan_result>
    {
        QSet<QString> dirs;
        if (!request.full)
        {
            dirs = request.directories;
            for (const auto& path : request.files)
                if (QDir::isAbsolutePath(path)) dirs.insert(QFileInfo(path).absolutePath());
        }
        QHash<QString, qint64> paths;
        scan_result result;
        result.manual = request.manual;
        if (!database_manager::folder_inputs(file, paths, result.before, dirs)) return {};
        const auto previous = result.before == encoded ? cached : decode(result.before);
        result.changes = compare_folders(previous, paths, roots, dirs, result.visited, result.unavailable);
        if (!dirs.isEmpty())
        {
            for (auto it = offline.cbegin(); it != offline.cend(); ++it)
                if (!dirs.contains(it.key())) result.unavailable.insert(it.key(), it.value());
        }
        for (const auto& ids : std::as_const(result.unavailable)) result.changes.unavailable_count += ids.size();
        result.after = result.changes.folders == previous ? result.before : encode(result.changes.folders);
        return result;
    }));
}

void folder_sync::finish()
{
    // 弹出菜单和模态对话框可能还持有当前列表项。
    if (QApplication::activePopupWidget() || QApplication::activeModalWidget())
    {
        QTimer::singleShot(200, this, &folder_sync::finish);
        return;
    }
    busy_ = false;
    const auto result = worker_.future().takeResult();
    // 移动文件时，源目录与目标目录的事件可能分两批到达。合并后再匹配。
    if (result && (!result->changes.removed.isEmpty() || !result->changes.added.isEmpty()) && !pending_.directories.isEmpty())
    {
        pending_.directories.unite(result->visited);
        pending_.manual |= result->manual;
        if (!delay_.isActive()) delay_.start(0);
        return;
    }
    QList<qint64> created;
    if (!result || (result->after != result->before && !db_->apply_folders(result->changes, result->before, result->after, &created)))
    {
        emit failed();
        if (!pending_.empty()) delay_.start(0);
        return;
    }
    const auto& changes = result->changes;
    snapshot_ = changes.folders;
    encoded_ = result->after;
    const auto watched = watcher_.directories();
    std::unordered_set<QString> existing(watched.cbegin(), watched.cend());
    QStringList add;
    for (const auto& dir : result->visited)
    {
        if (!changes.folders.contains(dir)) continue;
        if (!existing.count(dir)) add.append(dir);
        if (changes.folders[dir].recursive)
            roots_.remove(dir);
    }
    if (!add.isEmpty())
    {
        const auto failed = watcher_.addPaths(add);
        for (const auto& dir : std::as_const(add))
            if (!failed.contains(dir)) pending_.directories.insert(dir);
    }
    if (result->manual || changes.changed() || unavailable_ != result->unavailable)
    {
        unavailable_ = result->unavailable;
        emit synchronized(changes, result->manual, created);
    }
    if (!pending_.empty() && !delay_.isActive()) delay_.start(0);
}
