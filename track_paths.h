#ifndef TRACK_PATHS_H
#define TRACK_PATHS_H

#include "path_table.h"
#include <QFutureWatcher>
#include "playlist_data.h"

class QSqlDatabase;
class QThreadPool;

class track_paths final : public QObject
{
    Q_OBJECT

   public:
    track_paths();
    void reload(QThreadPool* pool = nullptr);
    void apply(const library_changes& changes);

    bool ready() const { return snapshot_.has_value(); }
    bool loading() const { return loading_; }
    const path_table& files() const { return snapshot_->files; }
    const QList<track_id>& ids() const { return snapshot_->ids; }
    QString path(track_id id) const;
    std::optional<track_id> id(const QString& path) const;

   signals:
    void loaded();

   private:
    struct snapshot
    {
        QList<track_id> ids;
        path_table files;
        QList<int> by_path;

        int position(track_id id) const;
        QList<int>::const_iterator lower_bound(const QString& path) const;
        QList<int>::const_iterator find(const QString& path) const;
        bool update(const library_changes& changes);
    };
    static std::optional<snapshot> read(QSqlDatabase db);

    std::optional<snapshot> snapshot_;
    QFutureWatcher<std::optional<snapshot>> worker_;
    bool loading_ = false;
    bool stale_ = false;
};
#endif
