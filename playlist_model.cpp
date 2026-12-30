#include <QFileInfo>
#include <QScrollBar>
#include <QTimer>
#include <QStringMatcher>
#include <QVarLengthArray>
#include <numeric>
#include <algorithm>

#include "playlist_model.h"
#include "playlist_catalog.h"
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

    int count() const { return static_cast<int>(rows.size()); }
    QStringView search_text(int row, const playlist_catalog::search_index& index) const
    {
        const auto* track = rows[row]->track_;
        return track ? QStringView(track->search) : index.at(rows[row]->search_slot_);
    }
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
    std::vector<std::unique_ptr<playlist_row>> rows;
    QList<qint64> ids;
    QFuture<playlist_catalog::search_index> search;
    QList<int> hits;
    bool filtered = false;
    bool was_expanded = false;
    QList<int> hidden_selection;
    int hidden_current = -1;
};

playlist_row* playlist_row::parent() const { return this == &group_->header ? nullptr : &group_->header; }
int playlist_row::childCount() const { return parent() ? 0 : group_->count(); }
playlist_row* playlist_row::child(int row) const { return row >= 0 && row < childCount() ? group_->rows[row].get() : nullptr; }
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
    if (!track_ && role != Qt::DisplayRole && role != Qt::EditRole && role != Qt::ToolTipRole &&
        role != Qt::UserRole && role != kArtistRole && role != kAlbumRole && role != kSearchTextRole) return {};
    if (!track_ && !view()->playlists()->materialize(*group_->rows[source_])) return {};
    if (column == 0)
    {
        switch (role)
        {
            case Qt::DisplayRole:
            case Qt::EditRole: return song_display_title(track_->song());
            case Qt::UserRole: return track_->path;
            case Qt::ToolTipRole: return song_tooltip_lines(track_->song()).join('\n');
            case kArtistRole: return song_display_artist(track_->song());
            case kAlbumRole: return song_display_album(track_->song());
            case kSearchTextRole: return track_->search;
        }
    }
    else
    {
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) return format_duration_ms(track_->duration_ms);
        if (role == Qt::UserRole) return track_->duration_ms;
        if (role == Qt::TextAlignmentRole) return int(Qt::AlignRight | Qt::AlignVCenter);
    }
    return {};
}

QString playlist_row::playlist_name() const { return group_->name; }
bool playlist_row::indexed() const { return !group_->ids.isEmpty(); }

QList<qint64> playlist_row::updated_ids(const playlist_delta& delta) const
{
    auto ids = group_->ids;
    if (!delta.removed.isEmpty())
    {
        const QSet<qint64> removed(delta.removed.cbegin(), delta.removed.cend());
        ids.removeIf([&](qint64 id) { return removed.contains(id); });
    }
    ids.append(delta.appended);
    return ids;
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

playlist_model::playlist_model(playlist_view* view) : QAbstractItemModel(view), view_(view) { searches_.setMaxThreadCount(1); }
playlist_model::~playlist_model()
{
    searches_.clear();
}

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
    return createIndex(row, column, list->rows[list->filtered ? list->hits.at(row) : row].get());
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
    row.track_ = &track;
    track.references.append(&row);
}

playlist_track* playlist_model::materialize(playlist_row& row)
{
    if (!row.track_)
    {
        const auto song = playlist_catalog::read(row.group_->ids.at(row.source_));
        if (!song) return nullptr;
        bind(row, *song);
        if (!width_pending_)
        {
            width_pending_ = true;
            QTimer::singleShot(0, this, [this] {
                width_pending_ = false;
                update_width();
            });
        }
    }
    return row.track_;
}

void playlist_model::load(playlist_group& group, const QList<Song>& songs, QList<qint64> ids)
{
    group.ids = std::move(ids);
    if (!group.ids.isEmpty() && group.search.resultCount() == 0)
        group.search = playlist_catalog::prepare_search(group.id, group.ids, &searches_);
    if (tracks_.empty() && !songs.isEmpty()) tracks_.reserve(songs.size());
    group.rows.resize(group.ids.isEmpty() ? songs.size() : group.ids.size());
    for (int i = 0; i < group.count(); ++i)
    {
        group.rows[i] = std::make_unique<playlist_row>();
        auto& row = *group.rows[i];
        row.group_ = &group;
        row.source_ = row.search_slot_ = i;
        if (group.ids.isEmpty()) bind(row, songs[i]);
    }
}

void playlist_model::unbind(playlist_row& row)
{
    if (!row.track_) return;
    auto& track = *row.track_;
    track.references.removeOne(&row);
    if (!track.references.isEmpty()) return;
    change_duration(track.duration_ms, -1);
    tracks_.erase(track.path);
}

void playlist_model::release(playlist_group& group)
{
    for (auto& row : group.rows) unbind(*row);
    group.hidden_selection.clear();
    group.hidden_current = -1;
    group.rows.clear();
    group.ids.clear();
    group.search.cancel();
    group.search = {};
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
    release(*groups_[pos]);
    groups_.erase(groups_.begin() + pos);
    for (int i = pos; i < rowCount(); ++i) group(i)->source_ = i;
    endRemoveRows();
    update_width();
}

bool playlist_model::patch(playlist_group& group, const playlist_delta& delta)
{
    if (group.awaiting_filter || group.search_failed || delta.removed.size() + delta.appended.size() > 64)
        return false;
    QList<Song> songs;
    for (const auto id : delta.appended)
    {
        auto song = playlist_catalog::read(id);
        if (!song) return false;
        songs.append(std::move(*song));
    }
    const auto root = index_of(&group.header);
    for (const auto id : delta.removed)
    {
        const int pos = static_cast<int>(group.ids.indexOf(id));
        if (pos < 0) continue;
        const int visible = group.visible_row(pos);
        if (visible >= 0) beginRemoveRows(root, visible, visible);
        unbind(*group.rows[pos]);
        group.rows.erase(group.rows.begin() + pos);
        group.ids.removeAt(pos);
        for (int i = pos; i < group.count(); ++i) group.rows[i]->source_ = i;
        const auto shift = [pos](QList<int>& rows)
        {
            rows.removeOne(pos);
            for (auto& i : rows) if (i > pos) --i;
        };
        shift(group.hits);
        shift(group.hidden_selection);
        if (group.hidden_current == pos) group.hidden_current = -1;
        if (group.hidden_current > pos) --group.hidden_current;
        if (visible >= 0) endRemoveRows();
    }
    for (int i = 0; i < songs.size(); ++i)
    {
        const int pos = group.count();
        auto row = std::make_unique<playlist_row>();
        row->group_ = &group;
        row->source_ = pos;
        bind(*row, songs.at(i));
        const bool show = keyword_.isEmpty() || row->track_->search.contains(keyword_, Qt::CaseInsensitive);
        const int visible = group.visible_count();
        if (show) beginInsertRows(root, visible, visible);
        if (!show && !group.filtered)
        {
            group.filtered = true;
            group.hits.resize(pos);
            std::iota(group.hits.begin(), group.hits.end(), 0);
        }
        if (show && group.filtered) group.hits.append(pos);
        group.ids.append(delta.appended.at(i));
        group.rows.push_back(std::move(row));
        if (show) endInsertRows();
    }
    changed(&group.header);
    update_width();
    return true;
}

void playlist_model::replace(playlist_row* list, const Playlist& playlist, QList<qint64> ids, const playlist_delta& delta)
{
    const auto size = ids.isEmpty() ? playlist.songs.size() : ids.size();
    auto& group = *list->group_;
    const QModelIndex root = index_of(list);
    const int count = group.visible_count();
    const bool expanded = list->isExpanded();
    if ((!delta.removed.isEmpty() || !delta.appended.isEmpty()) && patch(group, delta)) return;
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
    for (const auto& list : groups_)
    {
        if (list->ids.isEmpty() || list->search.isFinished()) continue;
        pending.setFuture(QFuture<void>(list->search));
        return false;
    }
    return true;
}

void playlist_model::filter(const QString& keyword) { project(keyword, nullptr); }

void playlist_model::project(const QString& keyword, const QHash<playlist_group*, QList<int>>* changed_groups)
{
    const bool clearing = keyword.isEmpty();
    if (clearing && keyword_.isEmpty()) return;
    const bool refine = !changed_groups && !keyword_.isEmpty() && keyword.contains(keyword_, Qt::CaseInsensitive);
    const QStringMatcher matcher(keyword, Qt::CaseInsensitive);
    playlist_catalog::search_index cached;
    const auto matches = [&](playlist_row& row)
    {
        if (row.group_->search_failed) return false;
        const auto text = row.group_->search_text(row.source_, cached);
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
                cached = list->search.result();
                if (cached.offsets.isEmpty()) cached = playlist_catalog::retry_search(list->id, list->ids);
                if (list->search_failed != cached.offsets.isEmpty())
                {
                    list->search_failed = cached.offsets.isEmpty();
                    changed(&list->header);
                }
            }
            if (changed_groups)
            {
                QList<int> toggles;
                const auto rows = changed_groups->constFind(list.get());
                for (int i : *rows)
                    if (matches(*list->rows[i]) != (list->visible_row(i) >= 0)) toggles.append(i);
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
                    if (matches(*list->rows[i])) hits.append(i);
            }
            else
            {
                for (int i = 0; i < list->count(); ++i)
                    if (matches(*list->rows[i])) hits.append(i);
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
                for (int i : std::as_const(group->hidden_selection)) selected.append(group->rows[i].get());
                group->hidden_selection.clear();
                if (!current && group->hidden_current >= 0) current = group->rows[group->hidden_current].get();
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
        std::optional<qint64> id;
        for (const auto& list : groups_)
        {
            if (list->ids.isEmpty()) continue;
            if (!id) id = playlist_catalog::song_id(it.key());
            if (!id) break;
            const auto pos = list->ids.indexOf(*id);
            if (pos >= 0 && !list->rows[pos]->track_)
                bind(*list->rows[pos], {it.key(), QFileInfo(it.key()).fileName(), it->duration_ms, it->title, it->artist, it->album});
        }
        auto found = tracks_.find(it.key());
        if (found == tracks_.end()) continue;
        auto& track = found->second;
        const auto& tags = it.value();
        change_duration(track.duration_ms, -1);
        change_duration(tags.duration_ms, 1);
        track.assign({it.key(), QFileInfo(it.key()).fileName(), tags.duration_ms, tags.title, tags.artist, tags.album});
        for (auto* row : std::as_const(track.references))
        {
            affected[row->group_].append(row->source_);
            updated.append(row);
        }
    }
    if (updated.isEmpty()) return;
    for (const auto* row : updated) changed(row);
    if (!keyword_.isEmpty()) project(keyword_, &affected);
    update_width();
}
