#include <QFileInfo>

#include "playlist_song_item.h"
#include "song_delegate.h"
#include "song_text.h"

QList<QTreeWidgetItem*> playlist_song_item::create(const QList<Song>& songs)
{
    QList<QTreeWidgetItem*> items;
    items.reserve(songs.size());
    for (const Song& song : songs) items.append(new playlist_song_item(song));
    return items;
}

playlist_song_item::playlist_song_item(const Song& song) : QTreeWidgetItem(kType), song_(song), search_(song_search_text(song))
{
    setText(1, format_duration_ms(song.duration_ms));
}

playlist_song_item* playlist_song_item::from(QTreeWidgetItem* item)
{
    return item != nullptr && item->type() == kType ? static_cast<playlist_song_item*>(item) : nullptr;
}

void playlist_song_item::update_tags(const scanned_song& tags)
{
    song_ = {path(), QFileInfo(path()).fileName(), tags.duration_ms, tags.title, tags.artist, tags.album};
    search_ = song_search_text(song_);
    setText(1, format_duration_ms(tags.duration_ms));
    emitDataChanged();
}

QVariant playlist_song_item::data(int column, int role) const
{
    if (column == 0)
    {
        switch (role)
        {
            case Qt::EditRole:
            case Qt::DisplayRole: return song_display_title(song_);
            case Qt::UserRole: return song_.file_path;
            case Qt::ToolTipRole: return song_tooltip_lines(song_).join('\n');
            case kArtistRole: return song_display_artist(song_);
            case kAlbumRole: return song_display_album(song_);
            case kSearchTextRole: return search_;
        }
    }
    else if (column == 1)
    {
        if (role == Qt::ToolTipRole) return text(1);
        if (role == Qt::UserRole) return song_.duration_ms;
        if (role == Qt::TextAlignmentRole) return int(Qt::AlignRight | Qt::AlignVCenter);
    }
    return QTreeWidgetItem::data(column, role);
}

void playlist_song_item::setData(int column, int role, const QVariant& value)
{
    if (column == 0 && role == Qt::UserRole)
    {
        song_.file_path = value.toString();
        emitDataChanged();
        return;
    }
    QTreeWidgetItem::setData(column, role, value);
}
