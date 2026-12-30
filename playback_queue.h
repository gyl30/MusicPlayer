#ifndef PLAYBACK_QUEUE_H
#define PLAYBACK_QUEUE_H

#include <QMap>
#include <cstdint>
#include <memory>
#include <utility>
#include "playlist_data.h"

class track_paths;

enum class playback_mode : uint8_t
{
    ListLoop,
    SingleLoop,
    Shuffle,
    Sequential
};

class playback_queue
{
   public:
    explicit playback_queue(std::shared_ptr<track_paths> paths) : paths_(std::move(paths)) {}

    enum class request { previous, next, finished };
    enum class action { unchanged, first, play, repeat, stop };
    enum class start { play, restore };

    playback_mode mode() const { return mode_; }
    const QString& path() const { return path_; }
    qint64 playlist_id() const { return playlist_id_; }
    int index() const { return order_.isEmpty() ? cursor_ : order_.at(cursor_); }
    bool in_library() const { return playlist_id_ == -1 && !path_.isEmpty(); }
    bool detached() const { return detached_; }
    bool restored() const { return restored_; }

    void replace_playlist(qint64 id, QList<track_id> tracks);
    playlist_edit patch_playlist(qint64 id, const playlist_delta& delta);
    void remove_playlist(qint64 id) { playlists_.remove(id); }

    void set_mode(playback_mode mode);
    bool select_playlist(qint64 id, int row);
    bool select_first();
    void select_path(const QString& path, start how = start::play);
    void set_library_order(QList<track_id> tracks);
    bool resume();
    void stop();
    action advance(request reason);
    QString next_path() const;
    bool rename_paths(const QMap<QString, QString>& renamed);

   private:
    bool attach(track_id song);
    void position(qint64 id, int row);
    const QList<track_id>& tracks() const;
    int count() const { return static_cast<int>(tracks().size()); }
    enum class round { from_current, fresh };
    void shuffle(round kind);
    int neighbor(int from, int step) const;
    QString path_at(int cursor) const;

    std::shared_ptr<track_paths> paths_;
    QMap<qint64, QList<track_id>> playlists_;
    QList<track_id> library_;
    playback_mode mode_ = playback_mode::ListLoop;
    QString path_;
    qint64 playlist_id_ = -1;
    int cursor_ = -1;
    QList<int> order_;
    bool detached_ = false;
    bool restored_ = false;
};

#endif
