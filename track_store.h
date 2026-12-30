#ifndef TRACK_STORE_H
#define TRACK_STORE_H

#include <QCache>
#include <QFutureWatcher>
#include <QThreadPool>
#include <QTimer>
#include <memory>
#include <utility>
#include "playlist_data.h"

class QSqlDatabase;
class track_paths;

class track_search
{
   public:
    static std::shared_ptr<const track_search> read(QSqlDatabase db, QThreadPool* writer = nullptr,
                                                    const track_search* previous = nullptr);
    QStringView text(track_id id) const;

   private:
    struct block
    {
        explicit block(track_id start = 0, QByteArray version = {}) : first(start), token(std::move(version)) {}
        track_id first;
        QByteArray token;
        QList<qsizetype> offsets;
        QString text;

        void append(track_id id, const QString& value);
        bool restore(const QString& file, qint64 budget);
        void save(const QString& file) const;
        quint64 checksum() const;
        qint64 bytes() const;
    };

    const block* find_block(track_id number) const;
    QList<block> blocks_;
};

class track_store
{
   public:
    track_store();
    ~track_store() { pool_.waitForDone(); }
    void prepare_library(track_paths& paths);
    void prepare();
    void invalidate();
    void library_updated(const library_changes& changes);
    std::optional<track_id> id_for_path(const QString& path);
    bool ready(QFutureWatcher<void>& watcher) const;
    std::shared_ptr<const track_search> snapshot() const;
    std::shared_ptr<const track_search> search();
    const Song* lookup(const QList<track_id>& order, int row, const QList<int>& hits);
    void update(track_id id, const Song& song);
    void clear_metadata() { songs_.clear(); ids_.clear(); }
    void cache_song(track_id id, const Song& song) { songs_.insert(id, new Song(song)); }
    QStringView text(track_id id, const track_search* index) const;

   private:
    QThreadPool pool_;
    QTimer compact_;
    QFutureWatcher<void> compacted_;
    QFuture<std::shared_ptr<const track_search>> pending_;
    std::shared_ptr<const track_search> previous_;
    QCache<track_id, Song> songs_{512};
    QCache<QString, track_id> ids_{512};
    QHash<track_id, QString> edits_;
};
#endif
