#include "track_paths.h"
#include "playlist_catalog.h"
#include "scoped_exit.h"

#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>
#include <QSet>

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

void track_paths::snapshot::append(track_id id, const QString& file)
{
    ids.append(id);
    files.append(file);
    by_path.insert(file, id);
}

std::optional<track_paths::snapshot> track_paths::read(QSqlDatabase db)
{
    QSqlQuery query(db);
    query.setForwardOnly(true);
    if (!query.exec("SELECT song_id,file_path FROM Songs ORDER BY song_id")) return {};
    snapshot data;
    while (query.next()) data.append(query.value(0).toLongLong(), query.value(1).toString());
    if (query.lastError().isValid()) return {};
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
    if (!changes.removed.isEmpty())
    {
        const QSet<QString> removed(changes.removed.cbegin(), changes.removed.cend());
        int next = 0;
        for (int i = 0; i < ids.size(); ++i)
        {
            if (removed.contains(files.at(i)))
            {
                by_path.remove(files.at(i));
                continue;
            }
            if (next != i)
            {
                ids[next] = ids.at(i);
                files[next] = std::move(files[i]);
            }
            ++next;
        }
        files.resize(next);
        ids.resize(next);
    }
    for (auto it = changes.renamed.cbegin(); it != changes.renamed.cend(); ++it)
    {
        if (!by_path.contains(it.key()) || by_path.contains(it.value())) return false;
        const auto id = by_path.take(it.key());
        files[position(id)] = it.value();
        by_path.insert(it.value(), id);
    }
    if (changes.added.isEmpty()) return true;
    if (changes.added.size() > 64) return false;
    QStringList keys;
    for (const auto id : changes.added) keys.append(QString::number(id));
    QSqlQuery query;
    if (!query.exec("SELECT song_id,file_path FROM Songs WHERE song_id IN (" + keys.join(',') + ") ORDER BY song_id")) return false;
    const auto expected = ids.size() + keys.size();
    while (query.next())
    {
        const auto id = query.value(0).toLongLong();
        if (!ids.isEmpty() && id <= ids.constLast()) return false;
        append(id, query.value(1).toString());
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
    const auto it = snapshot_->by_path.constFind(path);
    return it == snapshot_->by_path.cend() ? std::nullopt : std::optional<track_id>(*it);
}
