#include "track_paths.h"
#include "playlist_catalog.h"
#include "scoped_exit.h"

#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <numeric>
#include <utility>

track_paths::track_paths()
{
    connect(&worker_, &QFutureWatcherBase::finished, this, [this]
    {
        loading_ = false;
        if (std::exchange(stale_, false)) reload();
        else snapshot_ = worker_.future().takeResult();
        if (!loading_) emit loaded();
    });
}

int track_paths::snapshot::position(track_id id) const
{
    const auto it = std::lower_bound(ids.cbegin(), ids.cend(), id);
    return it != ids.cend() && *it == id ? static_cast<int>(it - ids.cbegin()) : -1;
}

QList<int>::const_iterator track_paths::snapshot::lower_bound(const QString& path) const
{
    return std::lower_bound(by_path.cbegin(), by_path.cend(), path, [this](int pos, const QString& file) { return files.view(pos) < file; });
}

QList<int>::const_iterator track_paths::snapshot::find(const QString& path) const
{
    const auto it = lower_bound(path);
    return it != by_path.cend() && files.view(*it) == path ? it : by_path.cend();
}

std::optional<track_paths::snapshot> track_paths::read(QSqlDatabase db)
{
    QSqlQuery query(db);
    query.setForwardOnly(true);
    if (!query.exec("SELECT song_id,file_path FROM Songs ORDER BY song_id")) return {};
    snapshot data;
    while (query.next())
    {
        data.ids.append(query.value(0).toLongLong());
        data.files.append(query.value(1).toString());
    }
    if (query.lastError().isValid()) return {};
    data.by_path.resize(data.files.size());
    std::iota(data.by_path.begin(), data.by_path.end(), 0);
    const auto less = [&](int a, int b) { return data.files.view(a) < data.files.view(b); };
    if (!std::is_sorted(data.by_path.cbegin(), data.by_path.cend(), less))
        std::sort(data.by_path.begin(), data.by_path.end(), less);
    return data;
}

void track_paths::reload(QThreadPool* pool)
{
    snapshot_.reset();
    if (loading_)
    {
        stale_ = true;
        return;
    }
    const auto db = QSqlDatabase::database();
    const auto file = db.databaseName();
    QSqlQuery size(db);
    if (file.isEmpty() || file == ":memory:" || !size.exec("SELECT 1 FROM Songs LIMIT 1 OFFSET 2048") || !size.next())
    {
        snapshot_ = read(db);
        return;
    }
    loading_ = true;
    worker_.setFuture(QtConcurrent::run(pool ? pool : QThreadPool::globalInstance(), [file]() -> std::optional<snapshot>
    {
        const auto name = QUuid::createUuid().toString();
        DEFER(QSqlDatabase::removeDatabase(name));
        auto source = QSqlDatabase::addDatabase("QSQLITE", name);
        source.setConnectOptions("QSQLITE_OPEN_READONLY");
        source.setDatabaseName(file);
        if (!source.open()) return {};
        return read(source);
    }));
}

bool track_paths::snapshot::update(const library_changes& changes)
{
    if (changes.added.size() > 64 || changes.renamed.size() > 64) return false;
    if (!changes.removed.isEmpty())
    {
        QList<int> remap(ids.size(), 0);
        for (const auto& path : changes.removed)
            if (const auto it = find(path); it != by_path.cend()) remap[*it] = -1;
        path_table kept;
        for (int i = 0; i < ids.size(); ++i)
        {
            if (remap.at(i) == -1) continue;
            remap[i] = static_cast<int>(kept.size());
            if (kept.size() != i) ids[kept.size()] = ids.at(i);
            kept.append(files.view(i));
        }
        files = std::move(kept);
        ids.resize(files.size());
        for (int& pos : by_path) pos = remap.at(pos);
        by_path.removeAll(-1);
    }
    for (auto it = changes.renamed.cbegin(); it != changes.renamed.cend(); ++it)
    {
        const auto old = find(it.key());
        if (old == by_path.cend() || find(it.value()) != by_path.cend()) return false;
        const int pos = *old;
        by_path.erase(old);
        files.replace(pos, it.value());
        by_path.insert(lower_bound(it.value()), pos);
    }
    if (changes.added.isEmpty()) return true;
    QStringList keys;
    for (const auto id : changes.added) keys.append(QString::number(id));
    QSqlQuery query;
    if (!query.exec("SELECT song_id,file_path FROM Songs WHERE song_id IN (" + keys.join(',') + ") ORDER BY song_id")) return false;
    const auto expected = ids.size() + keys.size();
    while (query.next())
    {
        const auto id = query.value(0).toLongLong();
        if (!ids.isEmpty() && id <= ids.constLast()) return false;
        const auto file = query.value(1).toString();
        by_path.insert(lower_bound(file), static_cast<int>(files.size()));
        ids.append(id);
        files.append(file);
    }
    return !query.lastError().isValid() && ids.size() == expected;
}

void track_paths::apply(const library_changes& changes)
{
    if (!changes.reset && changes.added.isEmpty() && changes.renamed.isEmpty() && changes.removed.isEmpty()) return;
    if (changes.reset || !snapshot_ || !snapshot_->update(changes)) reload();
}

QString track_paths::path(track_id id) const
{
    if (!ready())
    {
        const auto song = playlist_catalog::read(id);
        return song ? song->file_path : QString{};
    }
    const int pos = snapshot_->position(id);
    return pos < 0 ? QString{} : files().at(pos);
}

std::optional<track_id> track_paths::id(const QString& path) const
{
    if (!ready()) return playlist_catalog::song_id(path);
    const auto it = snapshot_->find(path);
    return it == snapshot_->by_path.cend() ? std::nullopt : std::optional<track_id>(ids().at(*it));
}
