#include "playback_library.h"
#include "analysis/library_analysis.h"
#include "playlist_manager.h"

#include <QSettings>
#include <QSqlDatabase>
#include <QtConcurrentRun>
#include <utility>

namespace
{
QList<track_id> read_order(const QString& file, library_grouping mode, const recording_groups& review)
{
    const auto level = review.isEmpty() ? library_catalog::detail::order_only : library_catalog::detail::full;
    const auto catalog = library_catalog::read(file, mode, {}, {}, level);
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
    connect(manager_, &playlist_manager::library_changed, this, &playback_library::invalidate);
    connect(manager_, &playlist_manager::songs_changed_in_playlist, this, &playback_library::invalidate);
    connect(manager_, &playlist_manager::songs_scanned, this, &playback_library::invalidate);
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
            loading_ = new QFutureWatcher<QList<track_id>>(this);
            connect(loading_, &QFutureWatcherBase::finished, this, [this]
            {
                auto* completed = std::exchange(loading_, nullptr);
                completed->deleteLater();
                // 只保留一次在途读取。期间变更的曲库或分组按最新状态重读。
                if (!grouping_)
                {
                    if (pending_) request();
                    return;
                }
                tracks_ = completed->result();
                if (std::exchange(pending_, false)) emit ready(tracks_);
            });
            loading_->setFuture(QtConcurrent::run([file, mode, review] { return read_order(file, mode, review); }));
            return;
        }
        tracks_ = read_order(file, mode, review);
    }
    pending_ = false;
    emit ready(tracks_);
}
