#include "folder_sync.h"
#include "database_manager.h"
#include <QtConcurrentRun>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <utility>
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

static folder_changes compare_folders(folder_snapshot previous, const std::unordered_set<QString>& songs, const QSet<QString>& roots)
{
    folder_changes result;
    result.folders = previous;
    auto unavailable = songs;
    std::unordered_set<QString> recursive(roots.cbegin(), roots.cend());
    std::unordered_set<QString> dirs;
    for (auto it = previous.cbegin(); it != previous.cend(); ++it)
        if (it->recursive)
            recursive.insert(it.key());
    for (const auto& path : songs)
        if (QDir::isAbsolutePath(path))
            dirs.insert(QFileInfo(path).absolutePath());
    for (const auto& dir : previous.keys()) dirs.insert(dir);

    QStringList pending(dirs.begin(), dirs.end());
    for (const auto& dir : recursive) pending.append(dir);
    std::unordered_set<QString> visited;
    QMap<QString, QStringList> lost, found;
    while (!pending.isEmpty())
    {
        const auto dir = pending.takeLast();
        if (!visited.insert(dir).second) continue;
        QStringList children;
        QFileInfoList others;
        auto now = enumerate(dir, recursive.count(dir) != 0, children, others);
        if (!now)
            continue;
        const auto old = previous.value(dir);
        if (!old.identity.isEmpty() && old.identity != now->identity)
            continue;
        for (const auto& child : children)
        {
            recursive.insert(child);
            pending.append(child);
        }
        result.folders.insert(dir, *now);
        for (auto it = now->files.cbegin(); it != now->files.cend(); ++it) unavailable.erase(it.key());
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
                    lost[it.value()].append(it.key());
                    unavailable.erase(it.key());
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
    for (const auto& path : unavailable)
        if (!QFileInfo(path).isFile()) result.unavailable.append(path);
    result.unavailable.sort();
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
            [this]
            {
                if (!pending_manual_)
                    delay_.start(350);
            });
    connect(&fallback_, &QTimer::timeout, this, [this] { request(); });
}

void folder_sync::start()
{
    fallback_.start(30000);
    request();
}

void folder_sync::include(const QString& folder)
{
    const auto path = QFileInfo(folder).canonicalFilePath();
    if (!path.isEmpty())
        roots_.insert(path);
    request();
}

void folder_sync::request(bool manual)
{
    pending_manual_ |= manual;
    delay_.start(0);
}

void folder_sync::scan()
{
    if (busy_)
    {
        again_ = true;
        return;
    }
    busy_ = true;
    manual_ = std::exchange(pending_manual_, false);
    worker_.setFuture(QtConcurrent::run([file = db_->database_path(), roots = roots_]() -> std::optional<scan_result>
    {
        std::unordered_set<QString> paths;
        scan_result result;
        if (!database_manager::folder_inputs(file, paths, result.before)) return {};
        result.changes = compare_folders(decode(result.before), paths, roots);
        result.after = encode(result.changes.folders);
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
    const auto result = worker_.result();
    QList<qint64> created;
    if (!result || (result->after != result->before && !db_->apply_folders(result->changes, result->before, result->after, &created)))
    {
        emit failed();
        if (std::exchange(again_, false)) request();
        return;
    }
    const auto& changes = result->changes;
    const auto watched = watcher_.directories();
    std::unordered_set<QString> existing(watched.cbegin(), watched.cend());
    QStringList add;
    for (const auto& dir : changes.folders.keys())
    {
        if (!existing.count(dir))
            add.append(dir);
        if (changes.folders[dir].recursive)
            roots_.remove(dir);
    }
    const bool registered = !add.isEmpty() && watcher_.addPaths(add).size() < add.size();
    if (manual_ || changes.changed() || unavailable_ != changes.unavailable)
    {
        unavailable_ = changes.unavailable;
        emit synchronized(changes, manual_, created);
    }
    if (std::exchange(again_, false) || registered)
        request();
}
