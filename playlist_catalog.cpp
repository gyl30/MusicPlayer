#include "playlist_catalog.h"
#include "playlist_manager.h"
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>

namespace playlist_catalog
{
std::optional<qint64> member_at(qint64 playlist_id, int row)
{
    if (row < 0) return {};
    QSqlQuery query;
    if (!query.prepare("SELECT ps.song_id,s.file_path,s.file_name,s.duration_ms,s.title,s.artist,s.album "
                       "FROM PlaylistSongs ps JOIN Songs s ON s.song_id=ps.song_id "
                       "WHERE ps.playlist_id=? ORDER BY ps.position,ps.song_id LIMIT 1 OFFSET ?")) return {};
    query.addBindValue(playlist_id);
    query.addBindValue(row);
    if (!query.exec() || !query.next()) return {};
    return query.value(0).toLongLong();
}

std::optional<QList<qint64>> song_ids(qint64 playlist_id)
{
    QSqlQuery query;
    query.setForwardOnly(true);
    if (!query.prepare("SELECT ps.song_id FROM PlaylistSongs ps JOIN Songs s ON s.song_id=ps.song_id "
                       "WHERE ps.playlist_id=? ORDER BY ps.position, ps.song_id")) return {};
    query.addBindValue(playlist_id);
    if (!query.exec()) return {};
    QList<qint64> ids;
    while (query.next()) ids.append(query.value(0).toLongLong());
    if (query.lastError().isValid()) return {};
    return ids;
}

std::optional<QMap<QString, qint64>> members(qint64 playlist_id, const QStringList& paths)
{
    QSqlQuery query;
    if (!query.prepare("SELECT s.song_id,s.file_name,s.title,s.artist,s.album,s.duration_ms FROM Songs s "
                       "JOIN PlaylistSongs ps ON ps.song_id=s.song_id WHERE ps.playlist_id=? AND s.file_path=?")) return {};
    query.bindValue(0, playlist_id);
    QMap<QString, qint64> result;
    for (const auto& path : paths)
    {
        query.bindValue(1, path);
        if (!query.exec()) return {};
        if (query.next()) result.insert(path, query.value(0).toLongLong());
        if (query.lastError().isValid()) return {};
    }
    return result;
}

snapshot load(const playlist_manager& source, qint64 playlist_id, const QString& name)
{
    constexpr int eager_limit = 2048;
    auto ids = song_ids(playlist_id);
    if (ids && ids->size() > eager_limit && read(ids->first()))
        return {{playlist_id, name, {}}, std::move(*ids)};
    auto playlist = source.get_playlist_by_id(playlist_id);
    if (!ids || playlist.id == -1) return {};
    return {std::move(playlist), std::move(*ids)};
}

QList<qint64> playlist_ids(track_id id)
{
    QSqlQuery query;
    query.prepare("SELECT playlist_id FROM PlaylistSongs WHERE song_id=? ORDER BY playlist_id");
    query.addBindValue(id);
    if (!query.exec()) return {};
    QList<qint64> ids;
    while (query.next()) ids.append(query.value(0).toLongLong());
    return ids;
}

std::optional<qint64> song_id(const QString& path)
{
    QSqlQuery query;
    query.prepare("SELECT song_id FROM Songs WHERE file_path=?");
    query.addBindValue(path);
    if (!query.exec() || !query.next()) return {};
    return query.value(0).toLongLong();
}

std::optional<qint64> duration_ms(const QString& path, bool& readable)
{
    QSqlQuery query;
    query.prepare("SELECT duration_ms FROM Songs WHERE file_path=?");
    query.addBindValue(path);
    readable = query.exec();
    if (!readable) return {};
    if (query.next()) return qMax<qint64>(0, query.value(0).toLongLong());
    readable = !query.lastError().isValid();
    return {};
}

std::optional<QStringList> playlists_for(track_id id)
{
    QSqlQuery query;
    if (!query.prepare("SELECT p.name FROM Playlists p JOIN PlaylistSongs ps USING(playlist_id) "
                       "WHERE ps.song_id=? ORDER BY p.playlist_id")) return {};
    query.addBindValue(id);
    if (!query.exec()) return {};
    QStringList names;
    while (query.next()) names.append(query.value(0).toString());
    if (query.lastError().isValid()) return {};
    return names;
}

std::optional<Song> read(qint64 id)
{
    QSqlQuery query;
    query.prepare("SELECT file_path,file_name,duration_ms,title,artist,album FROM Songs WHERE song_id=?");
    query.addBindValue(id);
    if (!query.exec() || !query.next()) return {};
    return Song{query.value(0).toString(), query.value(1).toString(), qMax<qint64>(0, query.value(2).toLongLong()),
                query.value(3).toString(), query.value(4).toString(), query.value(5).toString()};
}
}
