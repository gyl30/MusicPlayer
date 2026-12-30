#ifndef LIBRARY_CATALOG_H
#define LIBRARY_CATALOG_H

#include <QHash>
#include <QSet>
#include <memory>
#include <optional>
#include "playlist_data.h"

class track_search;

enum class library_grouping { none, artist, album };

struct library_catalog
{
    struct entry
    {
        QString path;
        QString title;
        QString artist;
        QString file_name;
        QString section;
        QString search;
        qint64 duration_ms = 0;
        mutable std::optional<bool> available;
        int parent = -1;
        int row = -1;
    };
    struct group
    {
        QString name;
        QList<int> members;
        QList<int> hits;
    };

    explicit library_catalog(library_grouping mode = library_grouping::none, std::shared_ptr<const track_search> index = {});
    static bool large();
    static std::shared_ptr<library_catalog> read(const QString& file, library_grouping mode, std::shared_ptr<const track_search> index);
    void append(track_id id, const Song& song);
    void assign(int pos, const Song& song);
    void organize();
    QStringView search_text(int pos) const;
    const QStringList& paths() const;

    library_grouping mode;
    std::shared_ptr<const track_search> index;
    QList<track_id> ids;
    QList<entry> rows;
    QHash<QString, int> positions;
    QList<group> groups;
    QSet<QString> durations;
    QList<Song> eager;
    bool review = false;

   private:
    mutable QStringList paths_;
};
#endif
