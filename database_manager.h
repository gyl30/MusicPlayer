#ifndef DATABASE_MANAGER_H
#define DATABASE_MANAGER_H

#include <QObject>
#include <QString>
#include <QList>
#include <QMap>
#include <QSet>
#include <QSqlDatabase>
#include <QTimer>
#include <optional>
#include "database_jobs.h"
#include "playlist_data.h"
#include "analysis/measurement.h"

struct folder_changes;
struct folder_track;
struct maintenance_song;
enum class maintenance_action;
class database_manager : public QObject
{
    Q_OBJECT

   public:
    explicit database_manager(QObject* parent = nullptr);
    ~database_manager() override;

    bool initialize();
    QString database_path() const { return db_.databaseName(); }
    static bool folder_inputs(const QString& file, QList<folder_track>& paths, QByteArray& snapshot, const QSet<QString>& dirs);
    bool apply_folders(const folder_changes& changes, const QByteArray& before, const QByteArray& after, QList<track_id>* created = nullptr);

    Playlist create_playlist(const QString& name);
    bool delete_playlist(qint64 playlist_id);
    bool rename_playlist(qint64 playlist_id, const QString& new_name);
    // 读取失败时 ok 为 false，用于区分“没有歌单”。
    QList<Playlist> get_all_playlist_summaries(bool* ok = nullptr);
    // 歌单不存在或读取失败时返回 id 为 -1 的空歌单，save_playlists 不接受这样的歌单。
    Playlist get_playlist_with_songs(qint64 playlist_id);
    // 在一个事务中导入旧版播放列表文件；source_id 标识文件内容，内容相同且未调用 finish_import 时不重复导入。
    bool import_playlists(const QList<Playlist>& playlists, const QString& source_id);
    // 旧文件已移走，清除导入标记。
    void finish_import();

    bool add_songs_to_playlist(qint64 playlist_id, const QStringList& file_paths, QList<qint64>* added = nullptr,
                               QList<track_id>* created = nullptr);
    transfer_result transfer_songs(const playlist_transfer& request, QMap<qint64, playlist_delta>& changes);
    bool unlink_songs(qint64 playlist_id, const QList<qint64>& ids);
    QList<LibrarySong> get_library_songs(bool* ok = nullptr);
    bool add_songs_to_library(const QStringList& file_paths, QList<track_id>* created = nullptr);
    using add_callback = std::function<void(bool, const QList<track_id>&, const QList<track_id>&)>;
    void add_songs_async(std::optional<qint64> playlist, const QStringList& paths, add_callback done);
    // 删除歌曲记录并移出所有歌单，affected_playlist_ids 返回受影响的歌单。
    std::optional<int> delete_songs(const QStringList& file_paths, QList<qint64>& affected_playlist_ids);
    static constexpr int undo_seconds = 8;
    bool undo_removal(QList<qint64>& playlists, QList<track_id>& songs);
    bool save_playlists(const QMap<qint64, Playlist>& playlists, QList<qint64>& changed_ids, QList<track_id>* created = nullptr);

    void request_scan();
    // 标记为未扫描，下次入队时重新读取时长和标签。
    using maintenance_callback = std::function<void(bool, const QList<maintenance_song>&)>;
    void maintain(maintenance_action action, const QList<maintenance_song>& songs, const QStringList& paths, maintenance_callback done);
    bool reset_scan_results(const QStringList& file_paths);
    void save_scan_results(const QStringList& paths, const QMap<QString, scanned_song>& results);

    static std::optional<QList<measured_track>> load_measurements(
        const QString& path, bool review, const std::function<bool()>& cancelled);
    void store_measurements(QList<measured_track> batch, std::function<void(QList<measured_track>)> done);
    bool merge_recordings(const QString& keep, const QString& remove, QList<qint64>& affected);
    void increment_play_count(const QString& file_path);
    void queue_play_count(const QString& file_path);

   signals:
    void scan_requested(const QStringList& paths);
    void scan_invalidated(const QStringList& paths);
    void scan_finished(const QStringList& paths, const QMap<QString, scanned_song>& updated);

   private:
    bool open_database();
    void run_job(QSqlDatabase& db, const database_jobs::job& job);
    QSqlDatabase db_;
    database_jobs jobs_;
    QTimer undo_timer_;
};

#endif
