#ifndef PLAYLIST_MANAGER_H
#define PLAYLIST_MANAGER_H

#include <QObject>
#include <QMap>
#include "playlist_data.h"

class database_manager;
class song_scanner;

class playlist_manager : public QObject
{
    Q_OBJECT

   public:
    explicit playlist_manager(QObject* parent = nullptr);
    ~playlist_manager() override;

    void initialize_and_load();

    [[nodiscard]] QList<Playlist> get_all_playlists() const;
    [[nodiscard]] Playlist get_playlist_by_id(qint64 id) const;
    [[nodiscard]] QList<LibrarySong> get_library_songs() const;
    void increment_play_count(const QString& file_path);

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

   signals:
    void playlist_added(const Playlist& new_playlist);
    void playlist_removed(qint64 playlist_id);
    void playlist_renamed(qint64 playlist_id);
    void songs_changed_in_playlist(qint64 playlist_id);
    // 后台扫描写入了时长和标签的歌曲，以文件路径为键。
    void songs_scanned(const QMap<QString, scanned_song>& results);
    void library_changed();

   private:
    void perform_migration();
    database_manager* db_manager_ = nullptr;
    song_scanner* scanner_ = nullptr;
};

#endif
