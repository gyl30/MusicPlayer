#ifndef PLAYLIST_MANAGER_H
#define PLAYLIST_MANAGER_H

#include <QObject>
#include <memory>
#include <QMap>
#include "playlist_data.h"

class library_repository;
class library_analysis;
class library_maintenance;
class folder_sync;
class database_manager;
class song_scanner;
class track_store;
class track_paths;

enum class library_load_result
{
    loaded,
    database_unreadable,
    // 数据库可用，但旧版播放列表文件没有导入，下次启动时重试。
    migration_failed
};

class playlist_manager : public QObject
{
    Q_OBJECT

   public:
    explicit playlist_manager(QObject* parent = nullptr);
    ~playlist_manager() override;

    library_load_result initialize_and_load();
    std::shared_ptr<track_paths> paths() const { return paths_; }
    std::shared_ptr<track_store> tracks() const { return tracks_; }
    library_repository* library() const { return library_; }
    library_analysis* analysis() const { return analysis_; }

    // 读取失败时 ok 为 false，用于区分“没有歌单”。
    [[nodiscard]] QList<Playlist> get_all_playlists(bool* ok = nullptr) const;
    // 歌单不存在或读取失败时返回 id 为 -1 的空歌单，save_playlists 不接受这样的歌单。
    [[nodiscard]] Playlist get_playlist_by_id(qint64 id) const;
    [[nodiscard]] QList<LibrarySong> get_library_songs(bool* ok = nullptr) const;
    transfer_result transfer_songs(const playlist_transfer& request);
    bool remove_playlist_links(qint64 playlist_id, const QList<qint64>& ids);
    void undo_removal();
    void increment_play_count(const QString& file_path);
    void queue_play_count(const QString& file_path);

    // 返回请求号。提交或回滚后，在管理器所在线程发出 add_songs_finished。
    quint64 add_songs_to_library_async(const QStringList& paths);
    quint64 add_songs_to_playlist_async(qint64 playlist_id, const QStringList& paths);

   public slots:
    bool create_new_playlist(const QString& name);
    bool delete_playlist(qint64 id);
    bool add_songs_to_playlist(qint64 playlist_id, const QStringList& file_paths);
    bool remove_songs_from_playlist(qint64 playlist_id, const QList<int>& song_indices);
    bool rename_playlist(qint64 id, const QString& new_name);
    bool sort_playlist(qint64 id);
    bool save_playlists(const QMap<qint64, Playlist>& playlists);
    bool add_songs_to_library(const QStringList& file_paths);
    bool delete_songs_from_library(const QStringList& file_paths);
    // 在后台重新读取音乐库中所有歌曲的时长和标签，找不到的文件保留原有信息。
    library_maintenance* maintenance() const { return maintenance_; }
    // 返回是否接受请求。后台失败通过 refresh_finished 通知。
    bool rescan_library();
    bool rescan_songs(QStringList paths);
    void refresh_folders();
    void watch_folder(const QString& folder);

   signals:
    void add_songs_finished(quint64 request_id, bool success, qsizetype added_count);
    void playlist_added(const Playlist& new_playlist);
    void playlist_removed(qint64 playlist_id);
    void playlist_renamed(qint64 playlist_id, const QString& name);
    void songs_changed_in_playlist(qint64 playlist_id, const playlist_delta& delta = {});
    // 后台扫描写入了时长和标签的歌曲，以文件路径为键。
    void songs_scanned(const QMap<QString, scanned_song>& results);
    void library_changed(const library_changes& changes = library_changes::reload());
    void library_updated(const library_changes& changes);
    void songs_about_to_be_removed(const QStringList& paths);
    void paths_changed(const QMap<QString, QString>& renamed, const QStringList& removed);
    void refresh_finished(const QString& message);

   private:
    // 没有旧文件或已导入时返回 true。
    bool perform_migration();
    quint64 add_songs_async(std::optional<qint64> playlist_id, const QStringList& paths);
    void songs_added(std::optional<qint64> playlist_id, const QList<track_id>& added, const QList<track_id>& created,
                     bool refresh = false);
    quint64 next_request_ = 0;
    quint64 revision_ = 0;
    library_repository* library_;
    std::shared_ptr<track_store> tracks_;
    std::shared_ptr<track_paths> paths_;
    library_analysis* analysis_;
    database_manager* db_manager_ = nullptr;
    library_maintenance* maintenance_ = nullptr;
    folder_sync* folders_ = nullptr;
    song_scanner* scanner_ = nullptr;
};

#endif
