#ifndef PLAYLIST_MODEL_H
#define PLAYLIST_MODEL_H

#include <QAbstractItemModel>
#include <QTreeView>
#include <QFutureWatcher>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "playlist_data.h"

namespace playlist_catalog { struct snapshot; }
class track_store;
class playlist_view;
class playlist_model;
struct playlist_group;
struct playlist_track;

struct playlist_edit
{
    QList<int> removed_rows;
    QList<track_id> appended;
};

// 播放、拖放和选择使用歌单原序，搜索只改变视图行号。
class playlist_row
{
   public:
    playlist_row* parent() const;
    int childCount() const;
    playlist_row* child(int row) const;
    int indexOfChild(const playlist_row* song) const;
    QVariant data(int column, int role) const;
    QString text(int column) const { return data(column, Qt::DisplayRole).toString(); }
    void set_playing(bool playing);
    QString playlist_name() const;
    void rename(const QString& name);
    void mark_unreadable();
    bool unreadable() const;
    bool indexed() const;
    std::optional<playlist_edit> prepare_edit(const playlist_delta& delta) const;
    int surviving_prefix(int end, const QList<qint64>& next) const;

    bool isHidden() const;
    bool isExpanded() const;
    void setExpanded(bool expanded);
    bool isSelected() const;
    void setSelected(bool selected);
    playlist_view* view() const;

   private:
    friend class playlist_model;
    friend struct playlist_group;
    playlist_group* group_ = nullptr;
    int source_ = -1;
    bool playing_ = false;
};

class playlist_model final : public QAbstractItemModel
{
   public:
    explicit playlist_model(playlist_view* view);
    ~playlist_model() override;
    int columnCount(const QModelIndex& = {}) const override { return 2; }
    int rowCount(const QModelIndex& parent = {}) const override;
    QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
    QModelIndex parent(const QModelIndex& index) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    Qt::DropActions supportedDropActions() const override { return Qt::MoveAction | Qt::CopyAction; }
    QModelIndex index_of(const playlist_row* row, int column = 0) const;
    static playlist_row* entry(const QModelIndex& index);
    playlist_row* group(int row) const;
    playlist_row* find_song(const playlist_row* list, const QString& path) const;

    playlist_row* append(qint64 id, const QString& name, const QList<Song>& songs);
    playlist_row* append(playlist_catalog::snapshot snapshot);
    void remove(playlist_row* list);
    void replace(playlist_row* list, const Playlist& playlist, QList<qint64> ids = {});
    void patch(playlist_row* list, const playlist_edit& edit);
    bool prepare_filter(QFutureWatcher<void>& pending) const;
    std::shared_ptr<track_store> store() const { return store_; }
    void filter(const QString& keyword);
    const QString& keyword() const { return keyword_; }
    void clear_hidden_selection();
    void update_tags(const QMap<QString, scanned_song>& results);
    void changed(const playlist_row* row);
    void update_width() const;

   private:
    friend class playlist_row;
    const Song* materialize(const playlist_row& row);
    void bind(playlist_row& row, const Song& song);
    void load(playlist_group& group, const QList<Song>& songs, QList<qint64> ids);
    void release(playlist_group& group);
    void unbind(playlist_row& row);
    void remove_rows(playlist_group& group, const QList<int>& removed);
    void change_duration(qint64 ms, int delta);
    void project(const QString& keyword, const QHash<playlist_group*, QList<int>>* changed_groups);

    bool width_pending_ = false;
    std::shared_ptr<track_store> store_;
    playlist_view* view_;
    std::vector<std::unique_ptr<playlist_group>> groups_;
    std::unordered_map<QString, playlist_track> tracks_;
    QHash<qint64, int> durations_;
    QSet<qint64> lazy_durations_;
    QString keyword_;
};

class playlist_view : public QTreeView
{
    Q_OBJECT

   public:
    playlist_view();
    playlist_model* playlists() const { return model_; }
    int topLevelItemCount() const { return model_->rowCount(); }
    playlist_row* topLevelItem(int row) const { return model_->group(row); }
    playlist_row* itemAt(const QPoint& point) const { return playlist_model::entry(indexAt(point)); }
    playlist_row* currentItem() const { return playlist_model::entry(currentIndex()); }
    void setCurrentItem(playlist_row* row, QItemSelectionModel::SelectionFlags flags = QItemSelectionModel::ClearAndSelect);
    QList<playlist_row*> selectedItems() const;
    void clearSelection();
    QRect visualItemRect(const playlist_row* row) const { return visualRect(model_->index_of(row)); }
    void scrollToItem(const playlist_row* row, ScrollHint hint = EnsureVisible) { scrollTo(model_->index_of(row), hint); }

   private:
    playlist_model* model_;
};

#endif
