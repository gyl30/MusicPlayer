#ifndef PLAYLIST_CATALOG_H
#define PLAYLIST_CATALOG_H

#include <QMap>
#include <optional>
#include "playlist_data.h"

class playlist_manager;

namespace playlist_catalog
{
struct snapshot
{
    Playlist playlist;
    // 歌单原序。小歌单另带歌曲详情，播放队列和列表共享同一份 ID。
    QList<track_id> ids;
};

std::optional<qint64> member_at(qint64 playlist_id, int row);
std::optional<QList<qint64>> song_ids(qint64 playlist_id);
std::optional<QMap<QString, qint64>> members(qint64 playlist_id, const QStringList& paths);
snapshot load(const playlist_manager& source, qint64 playlist_id, const QString& name);
QList<qint64> playlist_ids(track_id id);
std::optional<qint64> song_id(const QString& path);
std::optional<qint64> duration_ms(const QString& path, bool& readable);
std::optional<QStringList> playlists_for(track_id id);
std::optional<Song> read(qint64 id);
}
#endif
