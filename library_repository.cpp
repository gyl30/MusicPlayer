#include "library_repository.h"
#include "playlist_manager.h"
#include "track_paths.h"
#include "track_store.h"

#include <QSqlDatabase>
#include <QtConcurrentRun>

library_repository::library_repository(playlist_manager* manager) : QObject(manager), manager_(manager)
{
    reader_.setMaxThreadCount(1);
    connect(manager, &playlist_manager::library_updated, this, [this](const library_changes& changes)
    {
        if (changes.affects_order()) requests_.clear();
    });
}

QFuture<library_repository::snapshot> library_repository::request(library_grouping mode)
{
    auto& job = requests_[mode];
    if (job.isValid() && (!job.isFinished() || (job.resultCount() && job.resultAt(job.resultCount() - 1)))) return job;
    const auto file = QSqlDatabase::database().databaseName();
    const auto paths = manager_->paths();
    const auto index = manager_->tracks()->snapshot();
    const bool compact = paths->ready() && index;
    auto ids = compact ? paths->ids() : QList<track_id>{};
    auto files = compact ? paths->files() : QStringList{};
    job = QtConcurrent::run(&reader_, [file, mode, index, ids, files](QPromise<snapshot>& promise)
    {
        if (!ids.isEmpty())
        {
            auto order = library_catalog::read(file, mode, {}, {}, library_catalog::detail::order_only);
            if (order && order->ids == ids)
            {
                order->indexed_paths = files;
                order->index = index;
                order->durations.insert(QStringLiteral("100:00:00"));
                promise.addResult(snapshot(std::move(order)));
                return;
            }
        }
        auto catalog = library_catalog::read(file, mode, index, [&](snapshot order) { promise.addResult(std::move(order)); });
        promise.addResult(snapshot(std::move(catalog)));
    });
    return job;
}
