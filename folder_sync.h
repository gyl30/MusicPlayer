#ifndef FOLDER_SYNC_H
#define FOLDER_SYNC_H

#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QTimer>
#include <optional>

inline const QStringList kAudioFilePatterns{"*.mp3", "*.flac", "*.wav", "*.m4a", "*.ogg", "*.mp4", "*.webm", "*.aac"};

bool is_audio_filename(const QString& name);

// 记录目录里实际见过的文件，包括用户主动从音乐库移除的文件。
// 只有磁盘上新出现的路径才自动导入。
struct folder_state
{
    bool recursive = false;
    QString identity;
    QJsonObject files;
    bool operator==(const folder_state& other) const
    {
        return recursive == other.recursive && identity == other.identity && files == other.files;
    }
};
using folder_snapshot = QMap<QString, folder_state>;
using offline_tracks = QMap<QString, QList<qint64>>;

struct folder_track
{
    QString path;
    qint64 id;
    bool accounted = false;
};

struct folder_changes
{
    folder_snapshot folders;
    QMap<QString, QString> renamed;
    QMap<QString, qint64> original_ids;
    QStringList added;
    QStringList removed;
    QStringList modified;
    qsizetype unavailable_count = 0;
    bool confirmed_missing(const QString& path) const;
    bool changed() const { return !renamed.isEmpty() || !removed.isEmpty() || !added.isEmpty() || !modified.isEmpty(); }
};

class database_manager;
class folder_sync : public QObject
{
    Q_OBJECT
public:
    explicit folder_sync(database_manager* db, QObject* parent);
    void start();
    void request(bool manual = false);
    void include(const QString& folder);
    void added(const QStringList& paths);

signals:
    void synchronized(const folder_changes& changes, bool manual, const QList<qint64>& created);
    void failed();

private:
    void scan();
    void finish();
    database_manager* db_;
    QFileSystemWatcher watcher_;
    struct scan_request
    {
        bool full = false;
        bool manual = false;
        QSet<QString> directories;
        QStringList files;

        bool empty() const { return !full && directories.isEmpty() && files.isEmpty(); }
    };
    scan_request pending_;
    struct scan_result
    {
        folder_changes changes;
        offline_tracks unavailable;
        QSet<QString> visited;
        bool manual = false;
        QByteArray before;
        QByteArray after;
    };
    QFutureWatcher<std::optional<scan_result>> worker_;
    QTimer delay_;
    QTimer fallback_;
    QSet<QString> roots_;
    offline_tracks unavailable_;
    bool busy_ = false;
    folder_snapshot snapshot_;
    QByteArray encoded_;
};
#endif
