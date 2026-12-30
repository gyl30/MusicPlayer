#ifndef TRACK_STORE_H
#define TRACK_STORE_H

#include <QCache>
#include <QFutureWatcher>
#include <QThreadPool>
#include <QTimer>
#include <memory>
#include <optional>
#include "playlist_data.h"

class QSqlDatabase;

class track_search
{
   public:
    static std::shared_ptr<const track_search> read(QSqlDatabase db, QThreadPool* writer = nullptr);
    QStringView text(track_id id) const;

   private:
    bool restore(const QString& file, const QByteArray& token);
    void save(const QString& file, const QByteArray& token) const;
    quint64 checksum() const;

    QList<track_id> ids_;
    QList<qsizetype> offsets_;
    QString text_;
};

class track_store
{
   public:
    track_store();
    ~track_store() { pool_.waitForDone(); }
    void prepare();
    void invalidate();
    bool ready(QFutureWatcher<void>& watcher) const;
    std::shared_ptr<const track_search> snapshot() const;
    std::shared_ptr<const track_search> search();
    const Song* lookup(const QList<track_id>& order, int row, const QList<int>& hits);
    void clear_metadata() { songs_.clear(); }
    void cache_song(track_id id, const Song& song) { songs_.insert(id, new Song(song)); }
    void update(track_id id, const Song& song);
    QStringView text(track_id id, const track_search* index) const;

   private:
    QThreadPool pool_;
    QTimer compact_;
    QFuture<std::shared_ptr<const track_search>> pending_;
    QCache<track_id, Song> songs_{512};
    QHash<track_id, QString> edits_;
};
#endif
