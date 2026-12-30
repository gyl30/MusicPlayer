#ifndef PLAYBACK_QUEUE_H
#define PLAYBACK_QUEUE_H

#include <QMap>
#include <QStringList>
#include <cstdint>
#include <functional>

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
    struct source
    {
        std::function<QString(qint64, int)> playlist_path;
        std::function<QStringList()> library_paths;
        std::function<bool(const QString&)> library_contains;
    };
    struct playlist_position
    {
        qint64 id;
        int index;
        int count;
    };
    enum class request { previous, next, finished };
    enum class action { unchanged, first, play, repeat, stop };
    enum class start { play, restore };

    explicit playback_queue(source songs);
    playback_mode mode() const { return mode_; }
    const QString& path() const { return path_; }
    qint64 playlist_id() const { return playlist_id_; }
    int index() const { return order_.isEmpty() ? cursor_ : order_.at(cursor_); }
    bool in_library() const { return !library_.isEmpty(); }
    bool detached() const { return detached_; }
    bool restored() const { return restored_; }

    void set_mode(playback_mode mode);
    void select_playlist(playlist_position position, const QString& path, start how = start::play);
    void select_library(const QString& path, start how = start::play);
    bool resume();
    void stop();
    action advance(request reason);
    QString next_path() const;

    void detach(int surviving_prefix, int count);
    void attach(playlist_position position);
    bool rename_paths(const QMap<QString, QString>& renamed);
    bool remove_library_path(const QString& path);

   private:
    void build_library();
    enum class round { from_current, fresh };
    void shuffle(round kind);
    int neighbor(int from, int step) const;
    QString path_at(int cursor) const;

    source songs_;
    playback_mode mode_ = playback_mode::ListLoop;
    QString path_;
    qint64 playlist_id_ = -1;
    QStringList library_;
    int count_ = 0;
    int cursor_ = -1;
    QList<int> order_;
    bool detached_ = false;
    bool restored_ = false;
};

#endif
