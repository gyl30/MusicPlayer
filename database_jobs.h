#ifndef DATABASE_JOBS_H
#define DATABASE_JOBS_H

#include <QMap>
#include <QScopeGuard>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <variant>
#include "playlist_data.h"

class QSqlDatabase;

class database_jobs
{
public:
    struct scan_request {};
    struct scan_batch
    {
        QStringList paths;
        QMap<QString, scanned_song> results;
    };
    using play_counts = QMap<QString, qint64>;
    using add_songs = std::function<void(QSqlDatabase&)>;
    using job = std::variant<scan_request, scan_batch, play_counts, add_songs>;
    using handler = std::function<void(QSqlDatabase&, const job&)>;

    void start(const QString& source, handler run);
    void drain();
    void enqueue(job next);
    void count(const QString& path);

    auto edit()
    {
        std::unique_lock lock(mutex_);
        ++edits_;
        ready_.wait(lock, [this] { return !writer_busy_; });
        return qScopeGuard([this]
        {
            std::lock_guard guard(mutex_);
            --edits_;
            ready_.notify_one();
        });
    }

    // 仅在持有 edit 的主线程调用。
    qint64 pending_count(const QString& path) const;
    void invalidate_scans(const QStringList& paths);
    void discard_counts(const QStringList& paths);

private:
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<job> queue_;
    std::thread worker_;
    int edits_ = 0;
    bool writer_busy_ = false;
    bool stopping_ = false;
};

#endif
