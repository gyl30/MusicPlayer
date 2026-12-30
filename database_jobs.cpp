#include "database_jobs.h"
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include "log.h"
#include "scoped_exit.h"

void database_jobs::start(const QString& source, handler run)
{
    worker_ = std::thread([this, source, run = std::move(run)]
    {
        const auto name = QUuid::createUuid().toString();
        DEFER(QSqlDatabase::removeDatabase(name));
        auto db = QSqlDatabase::cloneDatabase(source, name);
        std::unique_lock lock(mutex_);
        for (;;)
        {
            ready_.wait(lock, [this] { return !edits_ && (stopping_ || !queue_.empty()); });
            if (queue_.empty()) return;
            auto next = std::move(queue_.front());
            queue_.pop_front();
            writer_busy_ = !std::holds_alternative<scan_request>(next);
            lock.unlock();
            if (!db.isOpen() && (!db.open() || !QSqlQuery(db).exec("PRAGMA foreign_keys = ON")))
            {
                LOG_ERROR("初始化后台数据库失败 {}", db.lastError().text().toStdString());
                db.close();
            }
            run(db, next);
            lock.lock();
            writer_busy_ = false;
            ready_.notify_all();
        }
    });
}

void database_jobs::drain()
{
    if (!worker_.joinable()) return;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_one();
    worker_.join();
}

void database_jobs::enqueue(job next)
{
    std::lock_guard lock(mutex_);
    if (std::holds_alternative<scan_request>(next) && !queue_.empty() && std::holds_alternative<scan_request>(queue_.back()))
        return;
    queue_.push_back(std::move(next));
    ready_.notify_one();
}

void database_jobs::count(const QString& path)
{
    std::lock_guard lock(mutex_);
    auto* counts = queue_.empty() ? nullptr : std::get_if<play_counts>(&queue_.back());
    if (!counts || counts->size() >= 64)
        counts = &std::get<play_counts>(queue_.emplace_back(play_counts{}));
    ++(*counts)[path];
    ready_.notify_one();
}

qint64 database_jobs::pending_count(const QString& path) const
{
    qint64 count = 0;
    for (const auto& item : queue_)
        if (const auto* counts = std::get_if<play_counts>(&item)) count += counts->value(path);
    return count;
}

void database_jobs::invalidate_scans(const QStringList& paths)
{
    for (auto& item : queue_)
        if (auto* scan = std::get_if<scan_batch>(&item))
            for (const auto& path : paths) scan->results.remove(path);
}

void database_jobs::discard_counts(const QStringList& paths)
{
    for (auto& item : queue_)
        if (auto* counts = std::get_if<play_counts>(&item))
            for (const auto& path : paths) counts->remove(path);
}
