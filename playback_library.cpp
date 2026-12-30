#include "playback_library.h"
#include "analysis/library_analysis.h"
#include "playlist_manager.h"
#include "library_repository.h"

#include <QSettings>
#include <QSqlDatabase>
#include <QtConcurrentRun>
#include <utility>

namespace
{
QList<track_id> order_of(const library_repository::snapshot& catalog, const recording_groups& review)
{
    if (!catalog) return {};
    QList<track_id> tracks;
    if (!review.isEmpty())
    {
        for (const auto& group : review)
            for (const auto& path : group)
                if (const int pos = catalog->positions.value(path, -1); pos >= 0)
                    tracks.append(catalog->ids.at(pos));
        return tracks;
    }
    tracks.reserve(catalog->ids.size());
    for (const auto& group : std::as_const(catalog->groups))
        for (const auto pos : group.members) tracks.append(catalog->ids.at(pos));
    return tracks;
}
}

playback_library::playback_library(playlist_manager* manager) : QObject(manager), manager_(manager)
{
    connect(manager_, &playlist_manager::library_updated, this, [this](const library_changes& changes)
    {
        if (changes.affects_order()) invalidate();
    });
}

void playback_library::invalidate()
{
    grouping_.reset();
}

void playback_library::set_review(bool on)
{
    reviewing_ = on;
    invalidate();
}

void playback_library::request()
{
    const auto saved = QSettings("MusicPlayer", "MusicPlayer").value("library/grouping").toString();
    const auto mode = saved == "artist" ? library_grouping::artist :
                      saved == "album" ? library_grouping::album : library_grouping::none;
    pending_ = true;
    if (loading_)
    {
        if (grouping_ != mode) invalidate();
        return;
    }
    if (grouping_ != mode)
    {
        grouping_ = mode;
        const auto file = QSqlDatabase::database().databaseName();
        const auto review = reviewing_ ? manager_->analysis()->groups() : recording_groups{};
        if (library_catalog::large())
        {
            auto* job = new QFutureWatcher<library_repository::snapshot>(this);
            loading_ = job;
            connect(job, &QFutureWatcherBase::resultReadyAt, this, [this, job, review](int part)
            {
                if (job != loading_ || part != 0) return;
                loading_ = nullptr;
                job->deleteLater();
                if (grouping_) tracks_ = order_of(job->resultAt(part), review);
                if (pending_) request();
            });
            if (review.isEmpty()) job->setFuture(manager_->library()->request(mode));
            else job->setFuture(QtConcurrent::run([file, mode]() -> library_repository::snapshot
            {
                return library_catalog::read(file, mode, {});
            }));
            return;
        }
        tracks_ = order_of(library_catalog::read(file, mode, {}), review);
    }
    pending_ = false;
    emit ready(tracks_);
}
