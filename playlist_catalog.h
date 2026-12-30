#ifndef PLAYLIST_CATALOG_H
#define PLAYLIST_CATALOG_H

#include <QFuture>
#include <QMap>
#include <optional>
#include "playlist_data.h"

class QThreadPool;
class playlist_manager;

namespace playlist_catalog
{
struct search_index
{
    QString text;
    QList<qsizetype> offsets;
    QStringView at(int row) const
    {
        return QStringView(text).sliced(offsets[row], offsets[row + 1] - offsets[row]);
    }
};

struct snapshot
{
    Playlist playlist;
    QList<qint64> ids;
    qsizetype size() const { return ids.isEmpty() ? playlist.songs.size() : ids.size(); }
};

std::optional<qint64> member_at(qint64 playlist_id, int row);
std::optional<QList<qint64>> song_ids(qint64 playlist_id);
std::optional<QMap<QString, qint64>> members(qint64 playlist_id, const QStringList& paths);
snapshot load(const playlist_manager& source, qint64 playlist_id, const QString& name);
std::optional<qint64> song_id(const QString& path);
std::optional<Song> read(qint64 id);
search_index retry_search(qint64 playlist_id, const QList<qint64>& ids);
QFuture<search_index> prepare_search(qint64 playlist_id, const QList<qint64>& ids, QThreadPool* pool);
}
#endif
