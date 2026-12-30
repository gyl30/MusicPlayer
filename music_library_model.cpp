#include "music_library_model.h"

#include <QCollator>
#include <QFileInfo>
#include <QStringMatcher>
#include <algorithm>
#include "song_delegate.h"
#include "song_text.h"
#include "playlist_catalog.h"
#include "track_store.h"

music_library_model::music_library_model(QObject* parent, std::shared_ptr<track_store> store)
    : QAbstractItemModel(parent), store_(std::move(store)) {}

QStringView music_library_model::search_text(const details& item) const
{
    return snapshot_ && item.search.isNull() ? snapshot_->text(item.id) : QStringView(item.search);
}

bool music_library_model::is_group(const QModelIndex& idx) const
{
    return mode_ != grouping::none && idx.isValid() && idx.internalId() == 0;
}

int music_library_model::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid())
    {
        if (!is_group(parent) || parent.column() != 0) return 0;
        return static_cast<int>(groups_[visible_groups_[parent.row()]].hits.size());
    }
    if (mode_ != grouping::none) return static_cast<int>(visible_groups_.size());
    return groups_.isEmpty() ? 0 : static_cast<int>(groups_.first().hits.size());
}

QModelIndex music_library_model::index(int row, int column, const QModelIndex& parent) const
{
    if (!hasIndex(row, column, parent)) return {};
    return createIndex(row, column, static_cast<quintptr>(parent.row() + 1));
}

QModelIndex music_library_model::parent(const QModelIndex& idx) const
{
    return idx.internalId() ? index(static_cast<int>(idx.internalId()) - 1, 0) : QModelIndex{};
}

Qt::ItemFlags music_library_model::flags(const QModelIndex& idx) const
{
    if (!idx.isValid()) return Qt::NoItemFlags;
    if (is_group(idx)) return Qt::ItemIsEnabled;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemNeverHasChildren;
}

QVariant music_library_model::data(const QModelIndex& idx, int role) const
{
    if (!idx.isValid()) return {};
    if (is_group(idx))
    {
        if (idx.column() != 0) return {};
        const auto& group = groups_[visible_groups_[idx.row()]];
        if (role == Qt::UserRole) return group.name;
        if (role == Qt::DisplayRole) return QString("%1 [%2]").arg(group.name, QString::number(group.members.size()));
        return {};
    }
    const int bucket = idx.internalId() ? visible_groups_[idx.parent().row()] : 0;
    const auto source = groups_[bucket].hits[idx.row()];
    const auto& song = songs_[source];
    const auto& meta = details_[source];
    const auto available = [&]
    {
        if (!meta.available) meta.available = QFileInfo(song.file_path).isFile();
        return *meta.available;
    };
    if (idx.column() == 1)
    {
        if (role == Qt::DisplayRole) return available() ? format_duration_ms(song.duration_ms) : QStringLiteral("失效");
        if (role == Qt::TextAlignmentRole) return int(Qt::AlignRight | Qt::AlignVCenter);
        return {};
    }
    switch (role)
    {
        case Qt::UserRole: return song.file_path;
        case Qt::DisplayRole: return song_display_title(song);
        case kPlayingRole: return song.file_path == playing_path_;
        case kArtistRole: return song_display_artist(song);
        case kAlbumRole: return song_display_album(song);
        case kSearchTextRole: return search_text(meta).toString();
        case Qt::ToolTipRole:
        {
            QStringList tip = song_tooltip_lines(song);
            const auto playlists = playlist_catalog::playlists_for(meta.id);
            if (!playlists) tip.append(QStringLiteral("歌单读取失败"));
            else tip.append(playlists->isEmpty() ? QStringLiteral("未加入歌单") : QString("所在歌单：%1").arg(playlists->join("、")));
            if (!available()) tip.append(QStringLiteral("文件不存在或无法访问"));
            return tip.join('\n');
        }
        default: return {};
    }
}

QModelIndex music_library_model::find_song(const QString& path) const
{
    const auto it = by_path_.find(path);
    if (it == by_path_.cend()) return {};
    const auto& meta = details_[it->second];
    return index(meta.row, 0, index(meta.parent_row, 0));
}

void music_library_model::set_playing_path(const QString& path)
{
    if (playing_path_ == path) return;
    const auto before = find_song(playing_path_);
    playing_path_ = path;
    for (const auto& idx : {before, find_song(path)})
        if (idx.isValid()) emit dataChanged(idx, idx.siblingAtColumn(1), {kPlayingRole});
}

void music_library_model::load(QList<LibrarySong> entries, grouping mode, bool review)
{
    beginResetModel();
    mode_ = mode;
    review_ = review;
    by_path_.clear();
    snapshot_ = store_ ? store_->snapshot() : nullptr;
    songs_.clear();
    details_.clear();
    by_path_.reserve(entries.size());
    songs_.reserve(entries.size());
    details_.reserve(entries.size());
    for (auto& entry : entries)
    {
        by_path_.emplace(entry.song.file_path, songs_.size());
        auto text = song_search_text(entry.song);
        if (snapshot_ && snapshot_->text(entry.id) == text) text = {};
        details_.append({std::move(text), {}, entry.id});
        songs_.append(std::move(entry.song));
    }
    order_ = sorted_song_order(songs_);
    update_durations();
    build_groups();
    endResetModel();
}

bool music_library_model::update_memberships(const playlist_delta& delta)
{
    if (review_ || (delta.appended.isEmpty() && delta.removed.isEmpty())) return false;
    for (const auto id : delta.appended + delta.removed)
    {
        const auto it = std::lower_bound(details_.cbegin(), details_.cend(), id,
                                        [](const details& item, track_id value) { return item.id < value; });
        if (it == details_.cend() || it->id != id) return false;
        const auto cell = index(it->row, 0, index(it->parent_row, 0));
        if (cell.isValid()) emit dataChanged(cell, cell, {Qt::ToolTipRole});
    }
    return true;
}

void music_library_model::update_tags(const QMap<QString, scanned_song>& tags)
{
    beginResetModel();
    QBitArray changed(songs_.size());
    bool duration_changed = false;
    for (auto it = tags.cbegin(); it != tags.cend(); ++it)
    {
        const auto found = by_path_.find(it.key());
        if (found == by_path_.end()) continue;
        const auto id = found->second;
        const auto& values = it.value();
        auto& song = songs_[id];
        changed.setBit(id);
        duration_changed |= values.duration_ms != song.duration_ms;
        song.title = values.title;
        song.artist = values.artist;
        song.album = values.album;
        song.duration_ms = values.duration_ms;
        details_[id].search = song_search_text(song);
        details_[id].available.reset();
    }
    update_song_order(songs_, order_, changed);
    if (duration_changed) update_durations();
    build_groups();
    endResetModel();
}

void music_library_model::update_durations()
{
    QSet<qint64> seconds;
    for (const auto& song : std::as_const(songs_))
        if (song.duration_ms > 0) seconds.insert(song.duration_ms / 1000);
    durations_ = {QStringLiteral("失效")};
    for (const auto sec : std::as_const(seconds)) durations_.insert(format_duration_ms(qMax<qint64>(1, sec * 1000)));
}

void music_library_model::regroup(grouping mode)
{
    beginResetModel();
    mode_ = mode;
    build_groups();
    endResetModel();
}

void music_library_model::build_groups()
{
    groups_.clear();
    if (mode_ == grouping::none)
    {
        groups_.append(group{{}, order_, {}});
    }
    else
    {
        const QString unknown = mode_ == grouping::artist ? QStringLiteral("未知歌手") : QStringLiteral("未知专辑");
        QMap<QString, QList<qsizetype>> members;
        for (const auto id : std::as_const(order_))
        {
            const auto& song = songs_[id];
            const auto& name = mode_ == grouping::artist ? song.artist : song.album;
            members[name.isEmpty() ? unknown : name].append(id);
        }
        for (auto it = members.begin(); it != members.end(); ++it)
            groups_.append(group{it.key(), std::move(it.value()), {}});
        QCollator collator;
        collator.setNumericMode(true);
        collator.setCaseSensitivity(Qt::CaseInsensitive);
        std::sort(groups_.begin(), groups_.end(), [&](const group& a, const group& b)
        {
            if ((a.name == unknown) != (b.name == unknown)) return b.name == unknown;
            return collator.compare(a.name, b.name) < 0;
        });
    }
    paths_.clear();
    paths_.reserve(songs_.size());
    for (const auto& group : std::as_const(groups_))
        for (auto id : group.members) paths_.append(songs_[id].file_path);
    project();
}

void music_library_model::filter(const QString& keyword)
{
    if (filter_ == keyword) return;
    beginResetModel();
    filter_ = keyword;
    project();
    endResetModel();
}

void music_library_model::project()
{
    const QStringMatcher matcher(filter_, Qt::CaseInsensitive);
    visible_groups_.clear();
    for (int i = 0; i < groups_.size(); ++i)
    {
        auto& group = groups_[i];
        group.hits = {};
        if (filter_.isEmpty()) group.hits = group.members;
        else
        {
            for (auto id : std::as_const(group.members))
            {
                auto& meta = details_[id];
                meta.row = -1;
                if (matcher.indexIn(search_text(meta)) >= 0) group.hits.append(id);
            }
            if (review_ && !group.hits.isEmpty()) group.hits = group.members;
        }
        if (group.hits.isEmpty()) continue;
        const int parent = mode_ == grouping::none ? -1 : static_cast<int>(visible_groups_.size());
        visible_groups_.append(i);
        int row = 0;
        for (auto id : std::as_const(group.hits))
        {
            details_[id].parent_row = parent;
            details_[id].row = row++;
        }
    }
}
