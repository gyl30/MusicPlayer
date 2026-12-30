#ifndef PLAYBACK_LIBRARY_H
#define PLAYBACK_LIBRARY_H

#include <QFutureWatcher>
#include "library_catalog.h"

class playlist_manager;

class playback_library : public QObject
{
    Q_OBJECT

   public:
    explicit playback_library(playlist_manager* manager);
    void set_review(bool on);
    void request();
    void cancel() { pending_ = false; }
    bool pending() const { return pending_; }

   signals:
    void ready(const QList<track_id>& tracks);

   private:
    void invalidate();
    playlist_manager* manager_;
    QFutureWatcher<std::shared_ptr<const library_catalog>>* loading_ = nullptr;
    std::optional<library_grouping> grouping_;
    QList<track_id> tracks_;
    bool reviewing_ = false;
    bool pending_ = false;
};

#endif
