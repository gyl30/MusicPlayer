#ifndef SONG_SCANNER_H
#define SONG_SCANNER_H

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QMap>
#include <QStringList>
#include "playlist_data.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

class song_scanner : public QObject
{
    Q_OBJECT

public:
    explicit song_scanner(QObject* parent = nullptr);
    ~song_scanner() override;
    void enqueue(const QStringList& paths);
    void invalidate(const QStringList& paths);
    void filter_invalidated(QMap<QString, scanned_song>& results);
    void acknowledge(const QStringList& paths);
    void shutdown();

signals:
    void songs_scanned(const QMap<QString, scanned_song>& results);

private:
    void scan_loop();
    scanned_song scan(const QString& path);
    static int interrupt(void* context);

    std::atomic<bool> stopped_{false};
    std::mutex mutex_;
    std::condition_variable ready_;
    bool awaiting_commit_ = false;
    std::deque<QString> pending_;
    enum class scan_state { scheduled, invalidated, retry };
    std::unordered_map<QString, scan_state> scheduled_;
    // 读取失败的文件当时的状态，文件没有变化时不再重复读取。
    struct file_state
    {
        qint64 size = -1;
        QDateTime modified;
        bool operator==(const file_state& other) const { return size == other.size && modified == other.modified; }
    };
    static file_state state_of(const QString& path);
    QHash<QString, file_state> failed_;
    std::thread worker_;
};

#endif
