#pragma once

#include <QObject>
#include <QFutureWatcher>
#include <QThreadPool>
#include <memory>
#include <QQueue>
#include <QSet>
#include <QTimer>
#include "measurement.h"
#include "../playlist_data.h"

class database_manager;
class QProcess;

struct analysis_snapshot;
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
    bool affects(const QString& current, const QString& changed) const { return index_.affects(mode_, current, changed); }
    bool busy() const { return busy_; }
    QString progress() const;
    const recording_groups& groups() const { return groups_; }
    const recording_cache& cache() const { return index_.tracks(); }
    bool merge(const QString& keep, const QString& remove);
    QList<LibrarySong> review_rows(const QList<LibrarySong>& library) const;

signals:
    void updated();
    void measurements_changed(const QStringList& paths);
    void progress_changed(const QString& text);
    void finished(bool review, const QString& message);
    void merged(const QString& removed, const QList<qint64>& playlists);

private:
    void pump();
    void launch(measured_track track);
    void flush();
    void finish();
    database_manager* db_;
    QTimer debounce_;
    normalization mode_ = normalization::off;
    normalization_index index_;
    QThreadPool pool_;
    QFutureWatcher<std::shared_ptr<analysis_snapshot>>* loading_ = nullptr;
    quint64 generation_ = 0;
    qsizetype count_ = 0;
    qsizetype writing_ = 0;
    QTimer flush_timer_;
    QList<measured_track> batch_;
    recording_groups groups_;
    QQueue<measured_track> pending_;
    QSet<QProcess*> active_;
    QFutureWatcher<recording_groups>* comparison_ = nullptr;
    int failed_ = 0;
    bool busy_ = false;
    bool review_ = false;
    QString program_;
    QStringList arguments_;
};
