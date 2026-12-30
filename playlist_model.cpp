#include <QFileInfo>
#include <QScrollBar>
#include <QTimer>
#include <QStringMatcher>
#include <QVarLengthArray>
#include <deque>
#include <numeric>
#include <algorithm>

#include "playlist_model.h"
#include "playlist_catalog.h"
#include "track_store.h"
#include "filtered_selection_model.h"
#include "song_delegate.h"
#include "song_text.h"

struct playlist_track
{
    void assign(const Song& song)
    {
        path = song.file_path;
        duration_ms = song.duration_ms;
        fields = song_text_fields(song);
        search = fields.search_text();
    }

    Song song() const { return fields.unpack(path, duration_ms); }

    QString path;
    qint64 duration_ms = 0;
    song_text_fields fields;
    QString search;
    QVarLengthArray<playlist_row*, 1> references;
};

struct playlist_group
{
    playlist_group(playlist_view* view, qint64 id, int index) : view(view), id(id)
    {
        header.group_ = this;
        header.source_ = index;
    }

    playlist_row& append_row()
    {
        auto* item = unused.isEmpty() ? &pool.emplace_back() : unused.takeLast();
        item->group_ = this;
        item->source_ = count();
        rows.push_back(item);
        return *item;
    }

    int count() const { return static_cast<int>(rows.size()); }
    int visible_count() const { return filtered ? static_cast<int>(hits.size()) : count(); }
    int visible_row(int source) const
    {
        if (!filtered) return source;
        const auto it = std::lower_bound(hits.cbegin(), hits.cend(), source);
        return it != hits.cend() && *it == source ? static_cast<int>(it - hits.cbegin()) : -1;
    }

    playlist_view* view;
    qint64 id;
    QString name;
    bool unreadable = false;
    bool search_failed = false;
    bool awaiting_filter = false;
    playlist_row header;
    // QModelIndex 持有行地址。编辑顺序时只移动指针。
    std::deque<playlist_row> pool;
    QList<playlist_row*> unused;
    std::vector<playlist_row*> rows;
    std::vector<playlist_track*> tracks;
    QList<qint64> ids;
    QList<int> hits;
    bool filtered = false;
    bool was_expanded = false;
    QList<int> hidden_selection;
    int hidden_current = -1;
};

playlist_row* playlist_row::parent() const { return this == &group_->header ? nullptr : &group_->header; }
int playlist_row::childCount() const { return parent() ? 0 : group_->count(); }
playlist_row* playlist_row::child(int row) const { return row >= 0 && row < childCount() ? group_->rows[row] : nullptr; }
int playlist_row::indexOfChild(const playlist_row* song) const { return song && song->parent() == this ? song->source_ : -1; }
playlist_view* playlist_row::view() const { return group_->view; }

QVariant playlist_row::data(int column, int role) const
{
    if (!parent())
    {
        if (column != 0) return {};
        if (role == Qt::UserRole) return group_->id;
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole || role == Qt::EditRole)
        {
            const auto count = (group_->unreadable || group_->search_failed) ? QStringLiteral("读取失败") : QString::number(group_->count());
            return normalize_display_text(QString("%1 [%2]").arg(group_->name, count));
        }
        return {};
    }
    if (column == 0 && role == kPlayingRole) return playing_;
    const auto* track = group_->tracks.empty() ? nullptr : group_->tracks[source_];
    if (!track && role != Qt::DisplayRole && role != Qt::EditRole && role != Qt::ToolTipRole &&
        role != Qt::UserRole && role != kArtistRole && role != kAlbumRole && role != kSearchTextRole) return {};
    const auto* cached = track ? nullptr : view()->playlists()->materialize(*this);
    if (!track && !cached) return {};
    const auto song = [&] { return track ? track->song() : *cached; };
    const auto duration = track ? track->duration_ms : cached->duration_ms;
    if (column == 0)
    {
        switch (role)
        {
            case Qt::DisplayRole:
            case Qt::EditRole: return song_display_title(song());
            case Qt::UserRole: return track ? track->path : cached->file_path;
            case Qt::ToolTipRole: return song_tooltip_lines(song()).join('\n');
            case kArtistRole: return song_display_artist(song());
            case kAlbumRole: return song_display_album(song());
            case kSearchTextRole: return track ? track->search : song_search_text(*cached);
        }
    }
    else
    {
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) return format_duration_ms(duration);
        if (role == Qt::UserRole) return duration;
        if (role == Qt::TextAlignmentRole) return int(Qt::AlignRight | Qt::AlignVCenter);
    }
    return {};
}

QString playlist_row::playlist_name() const { return group_->name; }
bool playlist_row::indexed() const { return !group_->ids.isEmpty(); }

std::optional<playlist_edit> playlist_row::prepare_edit(const playlist_delta& delta) const
{
    if (!indexed() || unreadable() || (delta.removed.isEmpty() && delta.appended.isEmpty())) return {};

    playlist_edit edit;
    edit.appended = delta.appended;
    if (delta.removed.size() == 1)
    {
        const auto pos = group_->ids.indexOf(delta.removed.first());
        if (pos >= 0) edit.removed_rows.append(static_cast<int>(pos));
    }
    else if (!delta.removed.isEmpty())
    {
        const QSet<qint64> removed(delta.removed.cbegin(), delta.removed.cend());
        for (int i = 0; i < group_->count(); ++i)
            if (removed.contains(group_->ids.at(i))) edit.removed_rows.append(i);
    }
    return edit;
}

int playlist_row::surviving_prefix(int end, const QList<qint64>& next) const
{
    const QSet<qint64> remaining(next.cbegin(), next.cend());
    end = std::min(end, group_->count());
    return static_cast<int>(std::count_if(group_->ids.cbegin(), group_->ids.cbegin() + end,
                                          [&](qint64 id) { return remaining.contains(id); }));
}

bool playlist_row::unreadable() const { return group_->unreadable; }

void playlist_row::rename(const QString& name)
{
    group_->name = name;
    view()->playlists()->changed(this);
}

void playlist_row::mark_unreadable()
{
    group_->unreadable = true;
    view()->playlists()->changed(this);
}

void playlist_row::set_playing(bool playing)
{
    playing_ = playing;
    view()->playlists()->changed(this);
}

bool playlist_row::isHidden() const
{
    return parent() ? group_->visible_row(source_) < 0 : view()->isRowHidden(source_, {});
}

bool playlist_row::isExpanded() const { return !parent() && view()->isExpanded(view()->playlists()->index_of(this)); }
void playlist_row::setExpanded(bool expanded) { view()->setExpanded(view()->playlists()->index_of(this), expanded); }
bool playlist_row::isSelected() const { return view()->selectionModel()->isSelected(view()->playlists()->index_of(this)); }
void playlist_row::setSelected(bool selected)
{
    auto command = selected ? QItemSelectionModel::Select : QItemSelectionModel::Deselect;
    view()->selectionModel()->select(view()->playlists()->index_of(this), command | QItemSelectionModel::Rows);
}

void playlist_model::clear_hidden_selection()
{
    if (keyword_.isEmpty()) return;
    for (const auto& group : groups_) group->hidden_selection.clear();
}

void playlist_view::clearSelection()
{
    selectionModel()->select(QItemSelection{}, QItemSelectionModel::Clear);
}

playlist_view::playlist_view() : model_(new playlist_model(this))
{
    setModel(model_);
    filtered_selection_model::install(this, [this] { model_->clear_hidden_selection(); });
    setSelectionBehavior(SelectRows);
}

void playlist_view::setCurrentItem(playlist_row* row, QItemSelectionModel::SelectionFlags flags)
{
    const auto index = model_->index_of(row);
    if (!index.isValid()) return;
    selectionModel()->setCurrentIndex(index, flags | QItemSelectionModel::Rows);
}

QList<playlist_row*> playlist_view::selectedItems() const
{
    QList<playlist_row*> selected;
    for (const auto& index : selectionModel()->selectedRows()) selected.append(playlist_model::entry(index));
    return selected;
}

playlist_model::playlist_model(playlist_view* view)
    : QAbstractItemModel(view), store_(std::make_shared<track_store>()), view_(view) {}
playlist_model::~playlist_model() = default;

playlist_row* playlist_model::entry(const QModelIndex& index) { return static_cast<playlist_row*>(index.internalPointer()); }
playlist_row* playlist_model::group(int row) const
{
    return row >= 0 && row < rowCount() ? &groups_[row]->header : nullptr;
}

int playlist_model::rowCount(const QModelIndex& parent) const
{
    if (!parent.isValid()) return static_cast<int>(groups_.size());
    const auto* node = entry(parent);
    return parent.column() == 0 && !node->parent() ? node->group_->visible_count() : 0;
}

QModelIndex playlist_model::index(int row, int column, const QModelIndex& parent) const
{
    if (!hasIndex(row, column, parent)) return {};
    if (!parent.isValid()) return createIndex(row, column, &groups_[row]->header);
    auto* list = entry(parent)->group_;
    return createIndex(row, column, list->rows[list->filtered ? list->hits.at(row) : row]);
}

QModelIndex playlist_model::parent(const QModelIndex& index) const
{
    return index.isValid() ? index_of(entry(index)->parent()) : QModelIndex{};
}

QModelIndex playlist_model::index_of(const playlist_row* row, int column) const
{
    if (!row) return {};
    const int n = row->parent() ? row->group_->visible_row(row->source_) : row->source_;
    return n < 0 ? QModelIndex{} : createIndex(n, column, row);
}

QVariant playlist_model::data(const QModelIndex& index, int role) const
{
    return index.isValid() ? entry(index)->data(index.column(), role) : QVariant{};
}

Qt::ItemFlags playlist_model::flags(const QModelIndex& index) const
{
    if (!index.isValid()) return Qt::ItemIsDropEnabled;
    auto flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDropEnabled;
    if (entry(index)->parent()) flags |= Qt::ItemIsDragEnabled | Qt::ItemNeverHasChildren;
    return flags;
}

void playlist_model::changed(const playlist_row* row)
{
    const auto left = index_of(row);
    if (left.isValid()) emit dataChanged(left, index_of(row, 1));
}

playlist_row* playlist_model::find_song(const playlist_row* list, const QString& path) const
{
    auto it = tracks_.find(path);
    if (it != tracks_.end())
        for (auto* row : it->second.references)
            if (row->parent() == list) return row;
    if (!list->group_->ids.isEmpty())
        if (auto id = playlist_catalog::song_id(path)) return list->child(static_cast<int>(list->group_->ids.indexOf(*id)));
    return nullptr;
}

void playlist_model::change_duration(qint64 ms, int delta)
{
    const qint64 seconds = ms > 0 ? ms / 1000 : -1;
    if ((durations_[seconds] += delta) == 0) durations_.remove(seconds);
}

void playlist_model::update_width() const
{
    QSet<QString> labels;
    for (auto it = durations_.cbegin(); it != durations_.cend(); ++it) labels.insert(format_duration_ms(it.key() == 0 ? 1 : it.key() * 1000));
    for (auto seconds : lazy_durations_) labels.insert(format_duration_ms(seconds == 0 ? 1 : seconds * 1000));
    view_->setColumnWidth(1, duration_column_width(view_, labels));
}

void playlist_model::bind(playlist_row& row, const Song& song)
{
    auto [it, inserted] = tracks_.try_emplace(song.file_path);
    auto& track = it->second;
    if (inserted)
    {
        track.assign(song);
        change_duration(song.duration_ms, 1);
    }
    row.group_->tracks.push_back(&track);
    track.references.append(&row);
}

const Song* playlist_model::materialize(const playlist_row& row)
{
    const auto* song = store_->lookup(row.group_->ids, row.source_, row.group_->hits);
    if (!song) return nullptr;
    const auto seconds = song->duration_ms > 0 ? song->duration_ms / 1000 : -1;
    if (!lazy_durations_.contains(seconds))
    {
        lazy_durations_.insert(seconds);
        if (!width_pending_)
        {
            width_pending_ = true;
            QTimer::singleShot(0, this, [this] {
                width_pending_ = false;
                update_width();
            });
        }
    }
    return song;
}

void playlist_model::load(playlist_group& group, const QList<Song>& songs, QList<qint64> ids)
{
    group.ids = std::move(ids);
    if (!group.ids.isEmpty()) store_->prepare();
    if (tracks_.empty() && !songs.isEmpty()) tracks_.reserve(songs.size());
    const auto count = group.ids.isEmpty() ? songs.size() : group.ids.size();
    group.rows.reserve(count);
    group.tracks.reserve(songs.size());
    for (int i = 0; i < count; ++i)
    {
        auto& row = group.append_row();
        if (group.ids.isEmpty()) bind(row, songs[i]);
    }
}

void playlist_model::unbind(playlist_row& row)
{
    auto& track = *row.group_->tracks[row.source_];
    track.references.removeOne(&row);
    if (!track.references.isEmpty()) return;
    change_duration(track.duration_ms, -1);
    tracks_.erase(track.path);
}

void playlist_model::release(playlist_group& group)
{
    if (group.ids.isEmpty())
        for (auto* row : group.rows) unbind(*row);
    group.tracks.clear();
    group.pool.clear();
    group.unused.clear();
    group.hidden_selection.clear();
    group.hidden_current = -1;
    group.rows.clear();
    group.ids.clear();
    group.search_failed = false;
    group.awaiting_filter = false;
    group.hits.clear();
    group.filtered = false;
}

playlist_row* playlist_model::append(qint64 id, const QString& name, const QList<Song>& songs)
{
    return append({{id, name, songs}, {}});
}

playlist_row* playlist_model::append(playlist_catalog::snapshot snapshot)
{
    const auto& [id, name, songs] = snapshot.playlist;
    const int pos = rowCount();
    auto list = std::make_unique<playlist_group>(view_, id, pos);
    list->name = name;
    load(*list, songs, std::move(snapshot.ids));
    beginInsertRows({}, pos, pos);
    groups_.push_back(std::move(list));
    endInsertRows();
    return group(pos);
}

void playlist_model::remove(playlist_row* list)
{
    const int pos = list->source_;
    beginRemoveRows({}, pos, pos);
    if (list->indexed()) lazy_durations_.clear();
    release(*groups_[pos]);
    groups_.erase(groups_.begin() + pos);
    for (int i = pos; i < rowCount(); ++i) group(i)->source_ = i;
    endRemoveRows();
    update_width();
}

void playlist_model::remove_rows(playlist_group& group, const QList<int>& removed)
{
    const auto root = index_of(&group.header);
    int first = -1, last = -1, visible = 0;
    for (const int pos : removed)
    {
        const int row = group.visible_row(pos);
        if (row < 0) continue;
        if (first < 0) first = row;
        last = row;
        ++visible;
    }
    // 非连续删除一次压缩顺序，再按稳定行地址重映射 Qt 持久索引。
    const bool layout = visible && last - first + 1 != visible;
    QModelIndexList before;
    if (layout)
    {
        emit layoutAboutToBeChanged({root});
        before = persistentIndexList();
    }
    else if (first >= 0) beginRemoveRows(root, first, last);

    lazy_durations_.clear();
    for (const int pos : removed)
    {
        auto* row = group.rows[pos];
        row->source_ = -1;
        row->playing_ = false;
        group.unused.append(row);
    }
    int dest = removed.first();
    for (int i = dest; i < group.count(); ++i)
    {
        auto* row = group.rows[i];
        if (row->source_ < 0) continue;
        row->source_ = dest;
        group.rows[dest] = row;
        group.ids[dest++] = group.ids.at(i);
    }
    group.rows.resize(dest);
    group.ids.resize(dest);
    const auto shifted = [&](int pos)
    {
        const auto it = std::lower_bound(removed.cbegin(), removed.cend(), pos);
        if (it != removed.cend() && *it == pos) return -1;
        return pos - static_cast<int>(it - removed.cbegin());
    };
    for (auto* rows : {&group.hits, &group.hidden_selection})
    {
        for (int& pos : *rows) pos = shifted(pos);
        rows->removeAll(-1);
    }
    group.hidden_current = shifted(group.hidden_current);
    if (group.filtered && group.hits.size() == group.count())
    {
        group.filtered = false;
        group.hits.clear();
    }

    if (layout)
    {
        QModelIndexList after;
        after.reserve(before.size());
        for (const auto& idx : before) after.append(index_of(entry(idx), idx.column()));
        changePersistentIndexList(before, after);
        emit layoutChanged({root});
    }
    else if (first >= 0) endRemoveRows();
    if (group.rows.empty())
    {
        group.pool.clear();
        group.unused.clear();
    }
}

void playlist_model::patch(playlist_row* list, const playlist_edit& edit)
{
    auto& group = *list->group_;
    if (!edit.removed_rows.isEmpty()) remove_rows(group, edit.removed_rows);

    QList<Song> songs;
    const bool reload = group.awaiting_filter || group.search_failed || edit.appended.size() > 64;
    if (!reload)
    {
        for (const auto id : edit.appended)
        {
            auto song = playlist_catalog::read(id);
            if (!song) break;
            songs.append(std::move(*song));
        }
    }
    if (reload || songs.size() != edit.appended.size())
    {
        auto ids = group.ids;
        ids.append(edit.appended);
        replace(list, {group.id, group.name, {}}, std::move(ids));
        return;
    }

    const auto root = index_of(list);
    for (int i = 0; i < songs.size(); ++i)
    {
        const auto& song = songs.at(i);
        const auto id = edit.appended.at(i);
        const int pos = group.count();
        store_->update(id, song);
        const bool show = keyword_.isEmpty() || song_search_text(song).contains(keyword_, Qt::CaseInsensitive);
        const int visible = group.visible_count();
        if (show) beginInsertRows(root, visible, visible);
        if (!show && !group.filtered)
        {
            group.filtered = true;
            group.hits.resize(pos);
            std::iota(group.hits.begin(), group.hits.end(), 0);
        }
        if (show && group.filtered) group.hits.append(pos);
        group.ids.append(id);
        group.append_row();
        if (show) endInsertRows();
    }
    changed(&group.header);
    update_width();
}

void playlist_model::replace(playlist_row* list, const Playlist& playlist, QList<qint64> ids)
{
    const auto size = ids.isEmpty() ? playlist.songs.size() : ids.size();
    auto& group = *list->group_;
    const QModelIndex root = index_of(list);
    const int count = group.visible_count();
    const bool expanded = list->isExpanded();
    if (list->indexed() || !ids.isEmpty())
    {
        lazy_durations_.clear();
        store_->invalidate();
        store_->prepare();
    }
    if (count) beginRemoveRows(root, 0, count - 1);
    release(group);
    if (count) endRemoveRows();
    if (size)
    {
        const bool waiting = !keyword_.isEmpty() && !ids.isEmpty();
        if (!waiting) beginInsertRows(root, 0, static_cast<int>(size) - 1);
        group.filtered = group.awaiting_filter = waiting;
        load(group, playlist.songs, std::move(ids));
        if (!waiting) endInsertRows();
    }
    group.name = playlist.name;
    group.unreadable = false;
    changed(list);
    if (!keyword_.isEmpty() && list->indexed()) view_->setRowHidden(list->source_, {}, true);
    list->setExpanded(expanded);
    update_width();
}

bool playlist_model::prepare_filter(QFutureWatcher<void>& pending) const
{
    return store_->ready(pending);
}

void playlist_model::filter(const QString& keyword) { project(keyword, nullptr); }

void playlist_model::project(const QString& keyword, const QHash<playlist_group*, QList<int>>* changed_groups)
{
    const bool clearing = keyword.isEmpty();
    if (clearing && keyword_.isEmpty()) return;
    const bool refine = !changed_groups && !keyword_.isEmpty() && keyword.contains(keyword_, Qt::CaseInsensitive);
    const QStringMatcher matcher(keyword, Qt::CaseInsensitive);
    const auto cached = clearing ? nullptr : store_->search();
    const auto matches = [&](const playlist_group& group, int i)
    {
        if (group.search_failed) return false;
        const auto text = group.ids.isEmpty() ? QStringView(group.tracks[i]->search) : store_->text(group.ids.at(i), cached.get());
        return keyword.size() == 1 ? text.contains(keyword.front(), Qt::CaseInsensitive) : matcher.indexIn(text) >= 0;
    };

    QList<playlist_row*> selected;
    playlist_row* current = nullptr;
    const int scroll = view_->verticalScrollBar()->value();
    QList<bool> expanded;
    for (const auto& list : groups_)
    {
        const bool open = list->header.isExpanded();
        if (keyword_.isEmpty()) list->was_expanded = open;
        expanded.append(clearing ? list->was_expanded : !changed_groups || open || list->header.isHidden());
    }

    bool reset = false;
    for (const auto& list : groups_)
    {
        if (changed_groups && (list->awaiting_filter || list->search_failed || !changed_groups->contains(list.get()))) continue;
        const bool can_refine = refine && !list->awaiting_filter && !list->search_failed;
        list->awaiting_filter = false;
        QList<int> hits;
        if (!clearing)
        {
            if (!changed_groups && !list->ids.isEmpty())
            {
                const bool failed = !cached;
                if (list->search_failed != failed)
                {
                    list->search_failed = failed;
                    changed(&list->header);
                }
            }
            if (changed_groups)
            {
                QList<int> toggles;
                const auto rows = changed_groups->constFind(list.get());
                for (int i : *rows)
                    if (matches(*list, i) != (list->visible_row(i) >= 0)) toggles.append(i);
                if (toggles.isEmpty()) continue;
                std::sort(toggles.begin(), toggles.end());
                QList<int> all;
                if (!list->filtered)
                {
                    all.resize(list->count());
                    std::iota(all.begin(), all.end(), 0);
                }
                const auto& before = list->filtered ? list->hits : all;
                std::set_symmetric_difference(before.cbegin(), before.cend(), toggles.cbegin(), toggles.cend(), std::back_inserter(hits));
            }
            else if (can_refine && list->filtered)
            {
                for (int i : std::as_const(list->hits))
                    if (matches(*list, i)) hits.append(i);
            }
            else
            {
                for (int i = 0; i < list->count(); ++i)
                    if (matches(*list, i)) hits.append(i);
            }
        }
        const bool filtered = !clearing && hits.size() != list->count();
        if (filtered == list->filtered && (!filtered || list->hits == hits)) continue;
        if (!reset)
        {
            selected = view_->selectedItems();
            current = view_->currentItem();
            for (const auto& group : groups_)
            {
                for (int i : std::as_const(group->hidden_selection)) selected.append(group->rows[i]);
                group->hidden_selection.clear();
                if (!current && group->hidden_current >= 0) current = group->rows[group->hidden_current];
                group->hidden_current = -1;
            }
            beginResetModel();
            reset = true;
        }
        list->filtered = filtered;
        list->hits = filtered ? std::move(hits) : QList<int>{};
    }
    keyword_ = keyword;
    if (reset)
    {
        endResetModel();
        for (auto* song : selected)
        {
            if (song->parent() && song->isHidden()) song->group_->hidden_selection.append(song->source_);
            else song->setSelected(true);
        }
        if (current && current->parent() && current->isHidden()) current->group_->hidden_current = current->source_;
        else if (current) view_->setCurrentItem(current, QItemSelectionModel::NoUpdate);
    }
    for (int i = 0; i < rowCount(); ++i)
    {
        const bool hide = !clearing && groups_[i]->visible_count() == 0 && !groups_[i]->unreadable && !groups_[i]->search_failed;
        if (view_->isRowHidden(i, {}) != hide) view_->setRowHidden(i, {}, hide);
        group(i)->setExpanded(!hide && expanded[i]);
    }
    if (reset && changed_groups) view_->verticalScrollBar()->setValue(scroll);
}

void playlist_model::update_tags(const QMap<QString, scanned_song>& results)
{
    QHash<playlist_group*, QList<int>> affected;
    QList<playlist_row*> updated;
    for (auto it = results.cbegin(); it != results.cend(); ++it)
    {
        std::optional<track_id> id;
        bool cached = false;
        const Song song{it.key(), QFileInfo(it.key()).fileName(), it->duration_ms, it->title, it->artist, it->album};
        for (const auto& list : groups_)
        {
            if (list->ids.isEmpty()) continue;
            if (!id)
            {
                id = playlist_catalog::song_id(it.key());
                if (!id) break;
            }
            const auto pos = list->ids.indexOf(*id);
            if (pos < 0) continue;
            if (!cached)
            {
                store_->update(*id, song);
                cached = true;
            }
            affected[list.get()].append(static_cast<int>(pos));
            updated.append(list->rows[pos]);
        }
        auto found = tracks_.find(it.key());
        if (found == tracks_.end()) continue;
        auto& track = found->second;
        change_duration(track.duration_ms, -1);
        change_duration(song.duration_ms, 1);
        track.assign(song);
        for (auto* row : std::as_const(track.references))
        {
            affected[row->group_].append(row->source_);
            updated.append(row);
        }
    }
    if (updated.isEmpty()) return;
    lazy_durations_.clear();
    for (const auto* row : updated) changed(row);
    if (!keyword_.isEmpty()) project(keyword_, &affected);
    update_width();
}
