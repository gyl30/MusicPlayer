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

    // 主线程的同步编辑只等当前事务结束。后台线程在下一项任务前让行。
    auto edit()
    {
        std::unique_lock lock(mutex_);
        ++edits_;
        ready_.wait(lock, [this] { return !active_; });
        return qScopeGuard([this]
        {
            std::lock_guard guard(mutex_);
            --edits_;
            ready_.notify_one();
        });
    }

    // 仅在持有 edit 的主线程调用。路径变更的事务先带上旧计数，提交后再取消旧任务。
    qint64 pending_count(const QString& path) const;
    void invalidate_scans(const QStringList& paths);
    void discard_counts(const QStringList& paths);

private:
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<job> queue_;
    std::thread worker_;
    int edits_ = 0;
    bool active_ = false;
    bool stopping_ = false;
};

#endif
