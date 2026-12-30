#include "music_library_model.h"

#include <QFileInfo>
#include <QStringMatcher>
#include <algorithm>
#include "song_delegate.h"
#include "song_text.h"
#include "playlist_catalog.h"
#include "track_store.h"
#include "track_paths.h"

music_library_model::music_library_model(QObject* parent, std::shared_ptr<track_store> store, std::shared_ptr<track_paths> paths)
    : QAbstractItemModel(parent), store_(store ? std::move(store) : std::make_shared<track_store>()), paths_(std::move(paths)) {}

bool music_library_model::is_group(const QModelIndex& idx) const
{
    return catalog_.mode != grouping::none && idx.isValid() && idx.internalId() == 0;
}

int music_library_model::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid())
    {
        if (!is_group(parent) || parent.column() != 0) return 0;
        return static_cast<int>(catalog_.groups[visible_groups_[parent.row()]].hits.size());
    }
    if (catalog_.mode != grouping::none) return static_cast<int>(visible_groups_.size());
    return catalog_.groups.isEmpty() ? 0 : static_cast<int>(catalog_.groups.first().hits.size());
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
        const auto& group = catalog_.groups[visible_groups_[idx.row()]];
        if (role == Qt::UserRole) return group.name;
        if (role == Qt::DisplayRole) return QString("%1 [%2]").arg(group.name, QString::number(group.members.size()));
        return {};
    }
    const int bucket = idx.internalId() ? visible_groups_[idx.parent().row()] : 0;
    const auto source = catalog_.groups[bucket].hits[idx.row()];
    if (role == Qt::TextAlignmentRole && idx.column() == 1) return int(Qt::AlignRight | Qt::AlignVCenter);
    if (role != Qt::DisplayRole && (idx.column() != 0 ||
        (role != Qt::UserRole && role != kPlayingRole && role != kArtistRole && role != kSearchTextRole &&
         role != kAlbumRole && role != Qt::ToolTipRole))) return {};
    if (!catalog_.indexed_paths.isEmpty())
    {
        const auto& path = catalog_.indexed_paths.at(source);
        if (role == Qt::UserRole) return path;
        if (role == kPlayingRole) return path == playing_path_;
    }
    const Song* song = nullptr;
    if (preview() || role == kAlbumRole || role == Qt::ToolTipRole)
    {
        song = detail(source);
        if (!song) return {};
    }
    const auto* meta = preview() ? nullptr : &catalog_.rows.at(source);
    const auto& path = meta ? meta->path : song->file_path;
    const auto available = [&]
    {
        auto it = available_.constFind(source);
        if (it != available_.cend()) return it.value();
        return *available_.insert(source, QFileInfo(path).isFile());
    };
    if (idx.column() == 1)
        return available() ? format_duration_ms(meta ? meta->duration_ms : song->duration_ms) : QStringLiteral("失效");
    switch (role)
    {
        case Qt::UserRole: return path;
        case Qt::DisplayRole: return meta ? meta->key.title : song_display_title(*song);
        case kPlayingRole: return path == playing_path_;
        case kArtistRole: return meta ? meta->key.artist : song_display_artist(*song);
        case kSearchTextRole: return meta ? catalog_.search_text(source).toString() : song_search_text(*song);
        case kAlbumRole:
        case Qt::ToolTipRole:
        {
            if (role == kAlbumRole) return song_display_album(*song);
            QStringList tip = song_tooltip_lines(*song);
            const auto playlists = playlist_catalog::playlists_for(catalog_.ids.at(source));
            if (!playlists) tip.append(QStringLiteral("歌单读取失败"));
            else tip.append(playlists->isEmpty() ? QStringLiteral("未加入歌单") : QString("所在歌单：%1").arg(playlists->join("、")));
            if (!available()) tip.append(QStringLiteral("文件不存在或无法访问"));
            return tip.join('\n');
        }
        default: return {};
    }
}

const Song* music_library_model::detail(int pos) const
{
    if (!catalog_.eager.isEmpty()) return &catalog_.eager.at(pos);
    const auto it = pending_metadata_.constFind(pos);
    return it == pending_metadata_.cend() ? store_->lookup(catalog_.ids, pos, {}) : &it.value();
}

int music_library_model::position(const QString& path) const
{
    if (!preview()) return catalog_.positions.value(path, -1);
    if (path.isEmpty()) return -1;
    const auto id = paths_ && paths_->ready() && !catalog_.indexed_paths.isEmpty() ? paths_->id(path) : store_->id_for_path(path);
    if (!id) return -1;
    const auto& ids = catalog_.ids;
    const auto it = std::lower_bound(ids.cbegin(), ids.cend(), *id);
    return it != ids.cend() && *it == *id ? static_cast<int>(it - ids.cbegin()) : -1;
}

QModelIndex music_library_model::find_song(const QString& path) const
{
    const auto pos = position(path);
    if (pos < 0) return {};
    const auto& meta = locations_.at(pos);
    return index(meta.row, 0, index(meta.parent, 0));
}

void music_library_model::set_playing_path(const QString& path)
{
    if (playing_path_ == path) return;
    const auto before = find_song(playing_path_);
    playing_path_ = path;
    for (const auto& idx : {before, find_song(path)})
        if (idx.isValid()) emit dataChanged(idx, idx.siblingAtColumn(1), {kPlayingRole});
}

std::shared_ptr<const track_search> music_library_model::snapshot() const
{
    return store_->snapshot();
}

void music_library_model::install(library_catalog catalog)
{
    beginResetModel();
    available_.clear();
    pending_metadata_.clear();
    pending_text_.clear();
    catalog_ = std::move(catalog);
    if (lazy()) store_->clear_metadata();
    project();
    endResetModel();
}

bool music_library_model::complete_preview(library_catalog& catalog)
{
    if (!preview() || !catalog_.indexed_paths.isEmpty() || !filter_.isEmpty() || catalog.mode != catalog_.mode ||
        catalog_.ids != catalog.ids || catalog_.groups.size() != catalog.groups.size()) return false;
    for (int i = 0; i < catalog.groups.size(); ++i)
    {
        const auto& old = catalog_.groups.at(i);
        const auto& group = catalog.groups.at(i);
        if (old.name != group.name || old.members != group.members) return false;
    }
    catalog.groups = std::move(catalog_.groups);
    catalog_ = std::move(catalog);
    return true;
}

void music_library_model::load(QList<LibrarySong> entries, grouping mode, bool review)
{
    library_catalog catalog(mode, snapshot());
    catalog.review = review;
    catalog.eager.reserve(entries.size());
    for (auto& item : entries)
    {
        catalog.append(item.id, item.song);
        catalog.eager.append(std::move(item.song));
    }
    catalog.organize();
    install(std::move(catalog));
}

bool music_library_model::apply(const library_changes& changes)
{
    if (preview()) return false;
    beginResetModel();
    available_.clear();
    const bool applied = catalog_.apply(changes);
    if (applied) project();
    endResetModel();
    return applied;
}

void music_library_model::invalidate_availability()
{
    available_.clear();
}

void music_library_model::update_indexed_tags(const QMap<QString, scanned_song>& tags)
{
    QBitArray changed(catalog_.ids.size());
    QHash<QString, QList<int>> additions;
    QHash<int, song_sort_key> keys;
    for (auto it = tags.cbegin(); it != tags.cend(); ++it)
    {
        const int pos = position(it.key());
        if (pos < 0 || (it->id && *it->id != catalog_.ids.at(pos))) continue;
        available_.remove(pos);
        const auto* old = detail(pos);
        if (!old) continue;
        Song song{it.key(), old->file_name, it->duration_ms, it->title, it->artist, it->album};
        keys.insert(pos, {song_display_title(song), song_display_artist(song), song.file_name});
        changed.setBit(pos);
        additions[library_catalog::section_for(catalog_.mode, song)].append(pos);
        if (!it->id)
        {
            pending_metadata_.insert(pos, song);
            pending_text_.insert(pos, song_search_text(song));
        }
        else
        {
            pending_metadata_.remove(pos);
            pending_text_.remove(pos);
            store_->cache_song(*it->id, song);
        }
    }
    if (keys.isEmpty()) return;
    for (const auto& group : std::as_const(catalog_.groups))
        if (std::any_of(group.members.cbegin(), group.members.cend(), [&](int pos) { return changed.testBit(pos); }))
            additions[group.name];
    const auto key = [&](int pos) -> song_sort_key
    {
        const auto found = keys.constFind(pos);
        if (found != keys.cend()) return found.value();
        const auto* song = detail(pos);
        if (!song) return {};
        return *keys.insert(pos, {song_display_title(*song), song_display_artist(*song), song->file_name});
    };
    auto next = catalog_;
    next.reorder(changed, std::move(additions), key);
    if (filter_.isEmpty() && next.groups.size() == catalog_.groups.size() &&
        std::equal(next.groups.cbegin(), next.groups.cend(), catalog_.groups.cbegin(),
                   [](const auto& a, const auto& b) { return a.name == b.name && a.members == b.members; }))
    {
        for (const auto& path : tags.keys())
        {
            const auto cell = find_song(path);
            if (cell.isValid()) emit dataChanged(cell, cell.siblingAtColumn(1));
        }
        return;
    }
    beginResetModel();
    catalog_ = std::move(next);
    project();
    endResetModel();
}

void music_library_model::update_tags(const QMap<QString, scanned_song>& tags)
{
    if (!catalog_.indexed_paths.isEmpty()) return update_indexed_tags(tags);
    QBitArray changed(catalog_.rows.size());
    QHash<QString, QList<int>> additions;
    QList<int> updated;
    bool refilter = false;
    const QStringMatcher matcher(filter_, Qt::CaseInsensitive);
    for (auto it = tags.cbegin(); it != tags.cend(); ++it)
    {
        const int pos = catalog_.positions.value(it.key(), -1);
        if (pos < 0 || (it->id && *it->id != catalog_.ids.at(pos))) continue;
        const auto old = catalog_.rows.at(pos).key;
        const auto section = catalog_.rows.at(pos).section;
        const Song song{it.key(), old.file_name, it->duration_ms, it->title, it->artist, it->album};
        available_.remove(pos);
        catalog_.assign(pos, song);
        const auto& item = catalog_.rows.at(pos);
        if (!catalog_.eager.isEmpty()) catalog_.eager[pos] = song;
        else store_->cache_song(catalog_.ids.at(pos), song);
        updated.append(pos);
        if (old.title != item.key.title || old.artist != item.key.artist || section != item.section)
        {
            changed.setBit(pos);
            additions[section];
            additions[item.section].append(pos);
        }
        if (!filter_.isEmpty() && (locations_.at(pos).row >= 0) != (matcher.indexIn(catalog_.search_text(pos)) >= 0))
            refilter = true;
    }
    if (additions.isEmpty() && !refilter)
    {
        for (int pos : std::as_const(updated))
        {
            const auto cell = find_song(catalog_.rows.at(pos).path);
            if (cell.isValid()) emit dataChanged(cell, cell.siblingAtColumn(1));
        }
        return;
    }
    beginResetModel();
    if (!additions.isEmpty()) catalog_.reorder(changed, std::move(additions));
    project();
    endResetModel();
}

void music_library_model::regroup(grouping mode)
{
    beginResetModel();
    catalog_.mode = mode;
    for (int i = 0; i < catalog_.eager.size(); ++i)
        catalog_.assign(i, catalog_.eager.at(i));
    catalog_.organize();
    project();
    endResetModel();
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
    const auto current = preview() ? store_->snapshot() : nullptr;
    const auto* index = current ? current.get() : catalog_.index.get();
    locations_.resize(catalog_.ids.size());
    auto* locations = locations_.data();
    visible_groups_.clear();
    for (int i = 0; i < catalog_.groups.size(); ++i)
    {
        auto& group = catalog_.groups[i];
        group.hits = {};
        if (filter_.isEmpty()) group.hits = group.members;
        else if (preview() && !catalog_.index)
        {
            for (auto id : std::as_const(group.members)) locations[id] = {};
        }
        else
        {
            for (auto id : std::as_const(group.members))
            {
                locations[id] = {};
                const auto text = pending_text_.constFind(id);
                const auto value = text != pending_text_.cend() ? QStringView(text.value()) :
                                   preview() ? store_->text(catalog_.ids.at(id), index) : catalog_.search_text(id);
                if (matcher.indexIn(value) >= 0) group.hits.append(id);
            }
            if (catalog_.review && !group.hits.isEmpty()) group.hits = group.members;
        }
        if (group.hits.isEmpty()) continue;
        const int parent = catalog_.mode == grouping::none ? -1 : static_cast<int>(visible_groups_.size());
        visible_groups_.append(i);
        int row = 0;
        for (auto id : std::as_const(group.hits))
            locations[id] = {parent, row++};
    }
}
