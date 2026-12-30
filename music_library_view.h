#ifndef MUSIC_LIBRARY_VIEW_H
#define MUSIC_LIBRARY_VIEW_H

#include <QPushButton>
#include <QSet>
#include <QFutureWatcher>
#include <QMap>
#include <functional>
#include <QTreeView>
#include <QThreadPool>
#include "music_library_model.h"

class QMenu;
class list_empty_hint;
class playlist_manager;
class song_delegate;

// 音乐库：列出所有导入过的音乐文件，与歌单无关地批量管理。
class music_library_view : public QTreeView
{
    Q_OBJECT

   public:
    explicit music_library_view(playlist_manager* manager, QWidget* parent = nullptr);

    void set_filter(const QString& keyword);
    void clearSelection() { selectionModel()->select(QItemSelection{}, QItemSelectionModel::Clear); }
    // 选中并聚焦第一首未被过滤的歌曲，分组时会展开它所在的分组。
    void focus_first_match();

    // 按当前显示顺序列出所有歌曲（忽略搜索过滤），数据有变化时先刷新。
    QStringList song_paths();
    bool contains_path(const QString& path);
    // 标记正在播放的歌曲，空路径清除标记；刷新后保持。
    void set_playing_path(const QString& file_path);

    using grouping = music_library_model::grouping;
    void set_grouping(grouping mode);

   public slots:
    void add_selected_to_playlist(qint64 playlist_id);
    void on_delete_action();
    void on_cleanup_invalid_action();

   signals:
    // 空音乐库中点击了“添加音乐”，button 用于定位菜单。
    void add_requested(QPushButton* button);
    void play_requested(const QString& file_path);
    void review_changed(bool reviewing);

   protected:
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

   private:
    void refresh(bool wait = false);
    void finish_load();
    void apply_tags();
    void update_rows(const std::function<void()>& change, const QMap<QString, QString>& renamed = {});
    void refresh_when_visible();
    void update_empty_hint();
    // 按当前分组方式设置缩进和组内显示的内容。
    void update_row_layout();
    void show_context_menu(const QPoint& position);
    void set_review(bool on);
    void add_library_tools(QMenu& menu, const QStringList& selected = {});
    void add_review_actions(QMenu& menu, const QModelIndex& item);
    [[nodiscard]] QStringList selected_paths() const;

    playlist_manager* manager_ = nullptr;
    song_delegate* delegate_ = nullptr;
    list_empty_hint* empty_hint_ = nullptr;
    music_library_model* model_ = nullptr;
    QThreadPool grouping_saves_;
    QFutureWatcher<std::shared_ptr<const library_catalog>>* loading_ = nullptr;
    QMap<QString, scanned_song> pending_tags_;
    QMap<QString, QString> pending_renames_;
    bool reload_ = false;
    bool focus_pending_ = false;
    grouping grouping_ = grouping::none;
    grouping saved_grouping_ = grouping::none;
    bool reviewing_ = false;
    // 用户折叠的分组名称，刷新后保持折叠。
    QSet<QString> collapsed_groups_;
    QString filter_;
    QStringList filtered_selection_;
    QString filtered_current_;
    // 隐藏时只记录数据已变化，显示时再重建，避免在歌单页操作时反复刷新。
    bool dirty_ = true;
    bool read_failed_ = false;
};

#endif
