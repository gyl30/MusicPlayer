#ifndef PLAYLIST_WINDOW_H
#define PLAYLIST_WINDOW_H

#include <QMainWindow>
#include <QList>
#include <QMap>
#include <QPoint>
#include <QUrl>
#include <QThreadPool>
#include <QFutureWatcher>
#include <memory>

#include "app_theme.h"
#include "playlist_data.h"
#include "player_window.h"

class playlist_view;
class playlist_row;
class QCloseEvent;
class QHBoxLayout;
class QPushButton;
class QLabel;
class QLineEdit;
class QStackedWidget;
class QTimer;
class music_library_view;
class list_empty_hint;

class playback_controller;
class playlist_manager;
class quick_editor;
class tray_icon;
class player_window;
class lyrics_widget;

class playlist_window : public QMainWindow
{
    Q_OBJECT

   public:
    explicit playlist_window(QWidget* parent = nullptr);
    ~playlist_window() override;

   private slots:
    void on_tree_item_double_clicked(playlist_row* item, int column);
    void on_song_tree_context_menu_requested(const QPoint& pos);
    void on_create_playlist_action();
    void on_rename_playlist_action();
    void on_delete_playlist_action();
    void on_add_songs_action();
    void on_add_folder_action();
    void on_remove_songs_action();
    void on_sort_playlist_action();
    void on_cleanup_invalid_action();
    void handle_song_drop(const QPoint& position);
    void handle_file_drop(const QList<QUrl>& urls, const QPoint& position);

    void on_playlist_added(const Playlist& new_playlist);
    void on_playlist_removed(qint64 playlist_id);
    void on_playlist_renamed(qint64 playlist_id, const QString& name);
    void on_songs_changed(qint64 playlist_id, const playlist_delta& delta = {});
    void on_paths_changed(const QMap<QString, QString>& renamed, const QStringList& removed);

    void handle_playback_finished();
    void on_playback_started(const QString& file_path, const QString& file_name);

    void on_next_requested();
    void on_previous_requested();
    void on_stop_requested();
    void on_play_requested();
    void toggle_playback();
    void seek_relative(qint64 offset_ms);
    void on_playback_mode_changed(playback_mode new_mode);

    void quit_application();

    void handle_playback_error_strategy(const QString& error_message);
    void on_file_unavailable(const QString& file_path);

   protected:
    void closeEvent(QCloseEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

   private:
    void setup_ui();
    void setup_connections();
    void set_lyrics_open(bool open);
    void update_lyrics_button();
    // 打开或关闭歌词时加宽或收回窗口，再摆放歌词面板。
    void update_lyrics_geometry();
    // 宽度足够时歌词与列表并排，否则歌词盖住列表区域，播放控制和歌词按钮始终可见。
    void place_lyrics_panel();
    [[nodiscard]] bool lyrics_fit_beside_list() const;
    // 歌词盖住列表时关闭歌词，用于搜索和切换列表。
    void uncover_list();
    void update_resize_handles();
    void show_theme_menu();
    void restore_window_size();
    void save_window_size() const;
    // Mac 主题的窗口按钮在左侧、标题居中，其他主题的窗口按钮在右侧。
    void arrange_title_bar();
    void clear_playing_indicator();
    void populate_playlists_on_startup();
    void show_load_error();
    void restore_playback_state();
    void save_playback_state();
    void generate_shuffled_list(playlist_row* playlist_item, int start_song_index = -1);
    playlist_row* find_song_item_by_path(const QString& file_path) const;
    void mark_restored_song_item(playlist_row* item);
    void play_song_item(playlist_row* item, bool increment_play_count, qint64 restore_position_ms = -1);
    void play_tree_item(playlist_row* item);
    // 只在用户主动播放时调用，自动切歌不改变用户的选择。
    void select_playing_item();
    bool play_first_song_in_list();
    void attach_playing_item(playlist_row* item);
    playlist_row* detached_neighbor(int step) const;
    // step 为 1 播放下一首，为 -1 播放上一首；没有可播放的歌曲时返回 false。
    bool step_song(int step);
    playlist_row* adjacent_item(int step) const;
    QString next_track_path() const;
    // 在随机播放顺序中前进或后退，还没有播放顺序时无法后退，返回 false。
    bool step_shuffle(playlist_row* playlist_item, int step);
    enum class song_transfer
    {
        copy,
        move
    };
    struct song_selection
    {
        qint64 playlist_id = -1;
        QStringList paths;
    };
    // 编辑歌单名称，playlist_id 为 -1 时新建歌单；text 为空时使用原来的名称。
    void edit_playlist_name(qint64 playlist_id, const QString& text = {});
    void save_playlist_name(qint64 playlist_id, const QString& name);
    void add_files_to_playlist(qint64 playlist_id, const QStringList& files);
    enum class import_source
    {
        files,
        folder
    };
    void show_add_menu(QPushButton* add_button);
    void import_to_library(import_source source);
    // 让用户选择文件夹并返回其中（含子文件夹）的音频文件；取消或没有音频文件时为空。
    QStringList choose_folder_audio_files();
    void play_library_song(const QString& file_path);
    // 按音乐库显示顺序（随机模式下打乱，以 file_path 开头）建立播放队列。
    void build_library_queue(const QString& file_path);
    void play_library_entry(int index, qint64 restore_position_ms = 0);
    bool step_library_queue(int step);
    void open_search();
    void close_search();
    void update_empty_hint();
    [[nodiscard]] bool library_page_active() const;
    [[nodiscard]] song_selection selected_songs() const;
    void remove_songs(const song_selection& songs);
    // position 为目标歌单中的插入位置，-1 表示追加到末尾。
    void transfer_songs(const song_selection& songs, qint64 target_id, song_transfer transfer, int position = -1);
    void apply_song_filter();
    void focus_search_result();

   private:
    playback_controller* controller_ = nullptr;
    playlist_manager* playlist_manager_ = nullptr;
    player_window* player_window_ = nullptr;
    lyrics_widget* lyrics_view_ = nullptr;
    QWidget* lyrics_panel_ = nullptr;
    // 打开歌词时窗口向右加宽的宽度，以及右侧空间不足时左移的距离，关闭时恢复。
    bool lyrics_widened_window_ = false;
    int lyrics_window_growth_ = 0;
    int lyrics_window_shift_ = 0;
    QPushButton* lyrics_button_ = nullptr;
    bool lyrics_open_ = false;
    QPushButton* theme_button_ = nullptr;
    QHBoxLayout* title_layout_ = nullptr;
    QLabel* title_label_ = nullptr;
    // 依次为最小化、最大化、关闭。
    QList<QPushButton*> window_buttons_;
    QList<QWidget*> resize_handles_;
    tray_icon* tray_icon_ = nullptr;

    playlist_view* song_tree_widget_ = nullptr;
    QFutureWatcher<void> search_ready_;
    bool filter_pending_ = false;
    bool focus_after_search_ = false;
    QLineEdit* search_edit_ = nullptr;
    list_empty_hint* empty_hint_ = nullptr;
    QStackedWidget* list_stack_ = nullptr;
    music_library_view* library_view_ = nullptr;

    // 启动时读取数据失败的说明，正常时为空。
    QString load_error_;

    playlist_row* currently_playing_item_ = nullptr;
    playlist_row* context_menu_item_ = nullptr;
    playlist_row* clicked_song_item_ = nullptr;
    playlist_row* restored_song_item_ = nullptr;
    QString current_playing_file_path_;
    qint64 current_playing_playlist_id_ = -1;
    // 正在播放的歌曲被移出歌单后，以它原来的位置决定上一首/下一首。
    int detached_index_ = -1;
    // 播放未加入歌单的歌曲时的播放队列；从歌单播放时为空。
    QStringList library_queue_;
    int library_queue_index_ = -1;
    // 队列中的当前歌曲只是上次退出时恢复的，还没有开始播放。
    bool restored_library_song_ = false;
    qint64 current_progress_ms_ = 0;
    qint64 current_duration_ms_ = 0;
    bool preload_requested_ = false;
    qint64 pending_restore_seek_ms_ = -1;
    qint64 last_saved_progress_ms_ = 0;

    QThreadPool playback_saves_;
    playback_mode current_mode_ = playback_mode::ListLoop;
    QList<int> shuffled_indices_;
    int current_shuffle_index_ = -1;

    // 播放失败后稍等再跳到下一首，期间开始播放或停止则取消。
    QTimer* skip_timer_ = nullptr;
    int consecutive_failures_ = 0;
    const int MAX_CONSECUTIVE_FAILURES = 5;
};

#endif
