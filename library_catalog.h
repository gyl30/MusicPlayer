#ifndef LIBRARY_CATALOG_H
#define LIBRARY_CATALOG_H

#include <QHash>
#include <QSet>
#include <memory>
#include <functional>
#include <optional>
#include "song_text.h"
#include <QBitArray>

class track_search;

enum class library_grouping { none, artist, album };

struct library_catalog
{
    struct entry
    {
        QString path;
        song_sort_key key;
        QString section;
        QString search;
        qint64 duration_ms = 0;
        mutable std::optional<bool> available;
    };
    struct group
    {
        QString name;
        QList<int> members;
        QList<int> hits;
    };

    explicit library_catalog(library_grouping mode = library_grouping::none, std::shared_ptr<const track_search> index = {});
    static bool large();
    enum class detail { full, order_only };
    using preview_callback = std::function<void(std::shared_ptr<library_catalog>)>;
    static std::shared_ptr<library_catalog> read(const QString& file, library_grouping mode,
                                                 std::shared_ptr<const track_search> index, preview_callback preview = {},
                                                 detail level = detail::full);
    void append(track_id id, const Song& song);
    void assign(int pos, const Song& song);
    bool apply(const library_changes& changes);
    void organize();
    using key_lookup = std::function<song_sort_key(int)>;
    void reorder(const QBitArray& changed, QHash<QString, QList<int>> additions, const key_lookup& lookup = {});
    static QString section_for(library_grouping mode, const Song& song);
    QStringView search_text(int pos) const;
    const QStringList& paths() const;

    library_grouping mode;
    std::shared_ptr<const track_search> index;
    QList<track_id> ids;
    QStringList indexed_paths;
    QList<entry> rows;
    QHash<QString, int> positions;
    QList<group> groups;
    QSet<QString> durations{QStringLiteral("失效")};
    QList<Song> eager;
    bool review = false;

   private:
    void sort_groups(const QCollator& collator);
    void sort_members(QList<int>& members, const QCollator& collator) const;
    bool less(int left, int right, const QCollator& collator) const;
    QHash<qint64, int> seconds_;
    mutable QStringList paths_;
};
#endif
