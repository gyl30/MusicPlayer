#pragma once

#include <QObject>
#include <QQueue>
#include <QSet>
#include <QTimer>
#include "measurement.h"
#include "../playlist_data.h"

class database_manager;
class QProcess;

// 所有 SQLite 读写都在主线程。解码在子进程进行，指纹比较使用独立的可取消线程。
class library_analysis final : public QObject
{
    Q_OBJECT
public:
    explicit library_analysis(database_manager* db, QObject* parent);
    ~library_analysis() override;
    void start(bool review);
    void cancel();
    void schedule();
    void invalidate();
    void set_mode(normalization mode);
    normalization mode() const { return mode_; }
    float gain(const QString& path) const;
    bool busy() const { return busy_; }
    QString progress() const;
    const recording_groups& groups() const { return groups_; }
    const recording_cache& cache() const { return cache_; }
    bool merge(const QString& keep, const QString& remove);
    QList<LibrarySong> review_rows(const QList<LibrarySong>& library) const;

signals:
    void updated();
    void progress_changed(const QString& text);
    void finished(bool review, const QString& message);
    void merged(const QString& removed, const QList<qint64>& playlists);

private:
    void pump();
    void launch(const QString& path);
    void finish();
    database_manager* db_;
    QTimer debounce_;
    normalization mode_ = normalization::off;
    QList<Song> songs_;
    recording_cache cache_;
    recording_groups groups_;
    QQueue<QString> pending_;
    QSet<QProcess*> active_;
    QThread* comparison_ = nullptr;
    int failed_ = 0;
    bool busy_ = false;
    bool review_ = false;
    QString program_;
    QStringList arguments_;
};
