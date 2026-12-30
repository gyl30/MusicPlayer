#ifndef PLAYLIST_DATA_H
#define PLAYLIST_DATA_H

#include <QString>
#include <QMap>
#include <optional>
#include <QList>
#include <QStringList>

using track_id = qint64;

struct Song
{
    QString file_path;
    QString file_name;
    qint64 duration_ms = 0;
    QString title;
    QString artist;
    QString album;
};

inline bool operator==(const Song& left, const Song& right) { return left.file_path == right.file_path && left.file_name == right.file_name; }

// 文件无法打开时的时长，区别于能打开但没有时长信息的 0。
constexpr qint64 kSongScanFailed = -1;

// 后台扫描得到的歌曲信息；标签缺失时为空字符串。
struct scanned_song
{
    qint64 duration_ms = kSongScanFailed;
    QString title;
    QString artist;
    QString album;
    std::optional<track_id> id;
};

struct library_changes
{
    QList<track_id> added;
    QStringList removed;
    QMap<QString, QString> renamed;
    QMap<QString, scanned_song> tags;
    bool memberships = false;
    bool availability = false;
    bool reset = false;

    bool affects_order() const
    {
        return reset || !added.isEmpty() || !removed.isEmpty() || !renamed.isEmpty() || !tags.isEmpty();
    }

    static library_changes links()
    {
        library_changes changes;
        changes.memberships = true;
        return changes;
    }

    static library_changes reload()
    {
        library_changes changes;
        changes.reset = true;
        return changes;
    }
};

// 音乐库中的一首歌及包含它的歌单名称。
struct LibrarySong
{
    Song song;
    QStringList playlists;
    track_id id = -1;
};

enum class song_transfer { copy, move };
enum class transfer_result { success, read_failed, write_failed };

struct playlist_transfer
{
    qint64 source;
    qint64 target;
    QStringList paths;
    song_transfer mode;
    int position = -1;
};

struct playlist_delta
{
    QList<qint64> appended;
    QList<qint64> removed;
};

struct playlist_edit
{
    QList<int> removed_rows;
    QList<track_id> appended;
};

struct Playlist
{
    qint64 id = -1;
    QString name;
    QList<Song> songs;
};

#endif
