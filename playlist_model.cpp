#include <QFileInfo>
#include <QScrollBar>
#include <QStringMatcher>
#include <QVarLengthArray>
#include <numeric>
#include <algorithm>

#include "playlist_model.h"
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
    playlist_row header;
    std::vector<playlist_row> rows;
    QList<int> hits;
    bool filtered = false;
    bool was_expanded = false;
    QList<int> hidden_selection;
    int hidden_current = -1;
};

playlist_row* playlist_row::parent() const { return track_ ? &group_->header : nullptr; }
int playlist_row::childCount() const { return track_ ? 0 : group_->count(); }
playlist_row* playlist_row::child(int row) const { return row >= 0 && row < childCount() ? &group_->rows[row] : nullptr; }
int playlist_row::indexOfChild(const playlist_row* song) const { return song && song->parent() == this ? song->source_ : -1; }
playlist_view* playlist_row::view() const { return group_->view; }

QVariant playlist_row::data(int column, int role) const
{
    if (!track_)
    {
        if (column != 0) return {};
        if (role == Qt::UserRole) return group_->id;
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole || role == Qt::EditRole)
        {
            const auto count = group_->unreadable ? QStringLiteral("读取失败") : QString::number(group_->count());
            return normalize_display_text(QString("%1 [%2]").arg(group_->name, count));
        }
        return {};
    }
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
            case kPlayingRole: return playing_;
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
    return track_ ? group_->visible_row(source_) < 0 : view()->isRowHidden(source_, {});
}

bool playlist_row::isExpanded() const { return !track_ && view()->isExpanded(view()->playlists()->index_of(this)); }
void playlist_row::setExpanded(bool expanded) { view()->setExpanded(view()->playlists()->index_of(this), expanded); }
bool playlist_row::isSelected() const { return view()->selectionModel()->isSelected(view()->playlists()->index_of(this)); }
void playlist_row::setSelected(bool selected)
{
    auto command = selected ? QItemSelectionModel::Select : QItemSelectionModel::Deselect;
    view()->selectionModel()->select(view()->playlists()->index_of(this), command | QItemSelectionModel::Rows);
}

class playlist_selection final : public QItemSelectionModel
{
   public:
    explicit playlist_selection(playlist_model* model) : QItemSelectionModel(model, model) {}

    void select(const QItemSelection& selection, SelectionFlags command) override
    {
        if (command.testFlag(Clear)) static_cast<playlist_model*>(model())->clear_hidden_selection();
        QItemSelectionModel::select(selection, command);
    }
};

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
    auto* previous = selectionModel();
    setSelectionModel(new playlist_selection(model_));
    delete previous;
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

playlist_model::playlist_model(playlist_view* view) : QAbstractItemModel(view), view_(view) {}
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
    return parent.column() == 0 && !node->track_ ? node->group_->visible_count() : 0;
}

QModelIndex playlist_model::index(int row, int column, const QModelIndex& parent) const
{
    if (!hasIndex(row, column, parent)) return {};
    if (!parent.isValid()) return createIndex(row, column, &groups_[row]->header);
    auto* list = entry(parent)->group_;
    return createIndex(row, column, &list->rows[list->filtered ? list->hits.at(row) : row]);
}

QModelIndex playlist_model::parent(const QModelIndex& index) const
{
    return index.isValid() ? index_of(entry(index)->parent()) : QModelIndex{};
}

QModelIndex playlist_model::index_of(const playlist_row* row, int column) const
{
    if (!row) return {};
    const int n = row->track_ ? row->group_->visible_row(row->source_) : row->source_;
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
    if (entry(index)->track_) flags |= Qt::ItemIsDragEnabled | Qt::ItemNeverHasChildren;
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
    if (it == tracks_.end()) return nullptr;
    for (auto* row : it->second.references)
        if (row->parent() == list) return row;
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

void playlist_model::load(playlist_group& group, const QList<Song>& songs)
{
    if (tracks_.empty()) tracks_.reserve(songs.size());
    group.rows.resize(songs.size());
    for (int i = 0; i < group.count(); ++i)
    {
        const Song& song = songs[i];
        auto [it, inserted] = tracks_.try_emplace(song.file_path);
        auto& track = it->second;
        if (inserted)
        {
            track.assign(song);
            change_duration(song.duration_ms, 1);
        }
        auto& row = group.rows[i];
        row.group_ = &group;
        row.source_ = i;
        row.track_ = &track;
        track.references.append(&row);
    }
}

void playlist_model::release(playlist_group& group)
{
    for (auto& row : group.rows)
    {
        auto& track = *row.track_;
        track.references.removeOne(&row);
        if (!track.references.isEmpty()) continue;
        change_duration(track.duration_ms, -1);
        tracks_.erase(track.path);
    }
    group.hidden_selection.clear();
    group.hidden_current = -1;
    group.rows.clear();
    group.hits.clear();
    group.filtered = false;
}

playlist_row* playlist_model::append(qint64 id, const QString& name, const QList<Song>& songs)
{
    const int pos = rowCount();
    auto list = std::make_unique<playlist_group>(view_, id, pos);
    list->name = name;
    load(*list, songs);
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

void playlist_model::replace(playlist_row* list, const Playlist& playlist)
{
    auto& group = *list->group_;
    const QModelIndex root = index_of(list);
    const int count = group.visible_count();
    const bool expanded = list->isExpanded();
    if (count) beginRemoveRows(root, 0, count - 1);
    release(group);
    if (count) endRemoveRows();
    if (!playlist.songs.isEmpty())
    {
        beginInsertRows(root, 0, static_cast<int>(playlist.songs.size()) - 1);
        load(group, playlist.songs);
        endInsertRows();
    }
    group.name = playlist.name;
    group.unreadable = false;
    changed(list);
    list->setExpanded(expanded);
    update_width();
}

void playlist_model::filter(const QString& keyword) { project(keyword, nullptr); }

void playlist_model::project(const QString& keyword, const QHash<playlist_group*, QList<int>>* changed_groups)
{
    const bool clearing = keyword.isEmpty();
    if (clearing && keyword_.isEmpty()) return;
    const bool refine = !changed_groups && !keyword_.isEmpty() && keyword.contains(keyword_, Qt::CaseInsensitive);
    const QStringMatcher matcher(keyword, Qt::CaseInsensitive);
    const auto matches = [&](const playlist_row& row)
    {
        const auto& text = row.track_->search;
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
        if (changed_groups && !changed_groups->contains(list.get())) continue;
        QList<int> hits;
        if (!clearing)
        {
            if (changed_groups)
            {
                QList<int> toggles;
                const auto rows = changed_groups->constFind(list.get());
                for (int i : *rows)
                    if (matches(list->rows[i]) != (list->visible_row(i) >= 0)) toggles.append(i);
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
            else if (refine && list->filtered)
            {
                for (int i : std::as_const(list->hits))
                    if (matches(list->rows[i])) hits.append(i);
            }
            else
            {
                for (int i = 0; i < list->count(); ++i)
                    if (matches(list->rows[i])) hits.append(i);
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
                for (int i : std::as_const(group->hidden_selection)) selected.append(&group->rows[i]);
                group->hidden_selection.clear();
                if (!current && group->hidden_current >= 0) current = &group->rows[group->hidden_current];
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
            if (song->track_ && song->isHidden()) song->group_->hidden_selection.append(song->source_);
            else song->setSelected(true);
        }
        if (current && current->track_ && current->isHidden()) current->group_->hidden_current = current->source_;
        else if (current) view_->setCurrentItem(current, QItemSelectionModel::NoUpdate);
    }
    for (int i = 0; i < rowCount(); ++i)
    {
        const bool hide = !clearing && groups_[i]->visible_count() == 0;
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
