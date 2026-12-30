#include "library_analysis.h"
#include "../database_manager.h"
#include <QPointer>
#include <QtConcurrentRun>
#include <utility>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>
#include <memory>

namespace {
constexpr auto mode_key = "playback/normalization";
constexpr int max_output = 4 * 1024 * 1024;
}

struct analysis_snapshot
{
    normalization_index index;
    QQueue<measured_track> pending;
    int failed = 0;
    qsizetype count = 0;
};

namespace {
using snapshot = std::shared_ptr<analysis_snapshot>;

snapshot read_snapshot(QPromise<snapshot>& promise, const QString& path, bool review)
{
    auto rows = database_manager::load_measurements(path, review, [&] { return promise.isCanceled(); });
    if (!rows) return {};
    auto result = std::make_shared<analysis_snapshot>();
    result->count = rows->size();
    for (auto& row : *rows)
    {
        if (promise.isCanceled()) return {};
        const QFileInfo file(row.path);
        if (!file.isFile()) { ++result->failed; continue; }
        const auto modified = file.lastModified().toMSecsSinceEpoch();
        if (file.size() == row.info.bytes && modified == row.info.modified)
            result->index.add(row.path, row.album, row.duration_ms, std::move(row.info));
        else
        {
            row.info = {};
            row.info.bytes = file.size();
            row.info.modified = modified;
            result->pending.enqueue(std::move(row));
        }
    }
    return result;
}
}

library_analysis::library_analysis(database_manager* db, QObject* parent) : QObject(parent), db_(db)
{
    const int saved = QSettings("MusicPlayer", "MusicPlayer").value(mode_key, 0).toInt();
    if (saved >= 0 && saved <= 2) mode_ = static_cast<normalization>(saved);
    QFile profile(":/analysis/ffmpeg.args");
    if (profile.open(QIODevice::ReadOnly | QIODevice::Text))
        arguments_ = QString::fromUtf8(profile.readAll()).split('\n', Qt::SkipEmptyParts);
    pool_.setMaxThreadCount(1);
    flush_timer_.setSingleShot(true);
    connect(&flush_timer_, &QTimer::timeout, this, &library_analysis::flush);
    debounce_.setSingleShot(true);
    connect(&debounce_, &QTimer::timeout, this, [this] { start(false); });
}

library_analysis::~library_analysis() { cancel(); }

void library_analysis::invalidate()
{
    const bool restart_review = review_;
    cancel();
    groups_.clear();
    emit updated();
    if (restart_review) start(true);
    else schedule();
}

void library_analysis::schedule()
{
    if (mode_ != normalization::off && !review_) debounce_.start(350);
}

void library_analysis::set_mode(normalization mode)
{
    mode_ = mode;
    QSettings("MusicPlayer", "MusicPlayer").setValue(mode_key, static_cast<int>(mode));
    if (mode == normalization::off && !review_) cancel();
    else if (!busy_ && groups_.isEmpty()) start(false);
    emit updated();
}

float library_analysis::gain(const QString& path) const { return index_.gain(mode_, path); }

QString library_analysis::progress() const
{
    if (loading_) return QStringLiteral("正在读取曲库");
    return QString("%1/%2").arg(count_ - pending_.size() - active_.size() - batch_.size() - writing_).arg(count_);
}

void library_analysis::cancel()
{
    flush();
    ++generation_;
    if (loading_) std::exchange(loading_, nullptr)->cancel();
    flush_timer_.stop();
    writing_ = 0;
    debounce_.stop();
    busy_ = review_ = false;
    emit progress_changed({});
    pending_.clear();
    for (auto* process : std::as_const(active_))
    {
        process->disconnect(this);
        process->kill();
        process->deleteLater();
    }
    active_.clear();
    if (comparison_) std::exchange(comparison_, nullptr)->cancel();
}

void library_analysis::start(bool review)
{
    cancel();
    busy_ = true;
    review_ = review;
    groups_.clear();
    auto* watcher = new QFutureWatcher<snapshot>(this);
    loading_ = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher]
    {
        watcher->deleteLater();
        if (watcher != loading_) return;
        loading_ = nullptr;
        const auto data = watcher->result();
        if (!data)
        {
            busy_ = false;
            emit finished(std::exchange(review_, false), "无法读取音乐库或分析缓存");
            return;
        }
        count_ = data->count;
        failed_ = data->failed;
        pending_ = std::move(data->pending);
        index_ = std::move(data->index);
        emit updated();
        if (!count_)
        {
            busy_ = false;
            if (std::exchange(review_, false)) emit finished(true, "音乐库里还没有歌曲");
            return;
        }
        program_ = QStandardPaths::findExecutable("ffmpeg");
        if (!pending_.isEmpty() && (program_.isEmpty() || !arguments_.contains("{input}")))
        {
            busy_ = false;
            emit finished(std::exchange(review_, false), "未找到分析程序，请安装支持 Chromaprint 的 FFmpeg");
            return;
        }
        pump();
    });
    watcher->setFuture(QtConcurrent::run(&pool_, [file = db_->database_path(), review](QPromise<snapshot>& promise)
    {
        promise.addResult(read_snapshot(promise, file, review));
    }));
}

void library_analysis::flush()
{
    flush_timer_.stop();
    if (batch_.isEmpty()) return;
    const auto size = batch_.size();
    writing_ += size;
    db_->store_measurements(std::exchange(batch_, {}), [self = QPointer(this), generation = generation_, size](QList<measured_track> saved)
    {
        if (!self || self->generation_ != generation) return;
        self->writing_ -= size;
        self->failed_ += static_cast<int>(size - saved.size());
        QStringList changed;
        for (auto& track : saved)
        {
            if (!self->review_)
            {
                track.info.fingerprint.clear();
                track.info.hash.clear();
            }
            self->index_.add(track.path, track.album, track.duration_ms, std::move(track.info));
            changed.append(track.path);
        }
        if (!changed.isEmpty()) emit self->measurements_changed(changed);
        self->pump();
    });
}

void library_analysis::launch(measured_track track)
{
    auto* process = new QProcess(this);
    active_.insert(process);
    auto args = arguments_;
    args[args.indexOf("{input}")] = QFileInfo(track.path).absoluteFilePath();
    auto complete = [this, process, track = std::move(track)](bool ok) mutable
    {
        if (!active_.remove(process)) return;
        auto m = ok ? recording_info::parse(process->readAllStandardError(), process->readAllStandardOutput()) : std::nullopt;
        process->deleteLater();
        if (m)
        {
            m->modified = track.info.modified;
            m->bytes = track.info.bytes;
            track.info = std::move(*m);
            batch_.append(std::move(track));
            if (batch_.size() >= 16) flush();
            else if (!flush_timer_.isActive()) flush_timer_.start(250);
        }
        else ++failed_;
        QTimer::singleShot(0, this, &library_analysis::pump);
    };
    connect(process, &QProcess::finished, this, [complete](int code, QProcess::ExitStatus status) mutable
    {
        complete(code == 0 && status == QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this, [complete](QProcess::ProcessError error) mutable
    {
        if (error == QProcess::FailedToStart) complete(false);
    });
    auto limit = [process](QProcess::ProcessChannel channel)
    {
        process->setReadChannel(channel);
        if (process->bytesAvailable() > max_output) process->kill();
    };
    connect(process, &QProcess::readyReadStandardError, process, [limit] { limit(QProcess::StandardError); });
    connect(process, &QProcess::readyReadStandardOutput, process, [limit] { limit(QProcess::StandardOutput); });
    QTimer::singleShot(180000, process, &QProcess::kill);
    process->start(program_, args, QIODevice::ReadOnly);
}

void library_analysis::pump()
{
    if (!busy_ || comparison_ || loading_) return;
    while (!pending_.isEmpty() && active_.size() < 3) launch(pending_.dequeue());
    if (!active_.isEmpty())
    {
        emit progress_changed("分析 " + progress());
        return;
    }
    flush();
    if (writing_) return;
    emit progress_changed("正在比对指纹…");
    if (!review_ || cache().size() < 2) { finish(); return; }
    auto* watcher = new QFutureWatcher<recording_groups>(this);
    comparison_ = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher]
    {
        watcher->deleteLater();
        if (comparison_ != watcher) return;
        comparison_ = nullptr;
        groups_ = watcher->result();
        finish();
    });
    watcher->setFuture(QtConcurrent::run(&pool_, [known = cache()](QPromise<recording_groups>& promise)
    {
        promise.addResult(match_recordings(known, [&] { return promise.isCanceled(); }));
    }));
}

void library_analysis::finish()
{
    const bool review = review_;
    busy_ = review_ = false;
    QString message = QString("已分析 %1 首").arg(cache().size());
    if (review) message += QString("，疑似重复 %1 组").arg(groups_.size());
    if (failed_) message += QString("，失败 %1 首，请检查文件及 FFmpeg 的 Chromaprint 支持").arg(failed_);
    emit progress_changed({});
    emit finished(review, message);
}

bool library_analysis::merge(const QString& keep, const QString& remove)
{
    auto group = std::find_if(groups_.begin(), groups_.end(), [&](const auto& paths)
    {
        return paths.contains(keep) && paths.contains(remove);
    });
    if (group == groups_.end() || !cache().value(keep).current(keep) || !cache().value(remove).current(remove)) return false;
    QList<qint64> affected;
    if (!db_->merge_recordings(keep, remove, affected)) return false;
    group->removeAll(remove);
    if (group->size() < 2) groups_.erase(group);
    index_.remove(remove);
    emit merged(remove, affected);
    emit updated();
    return true;
}

QList<LibrarySong> library_analysis::review_rows(const QList<LibrarySong>& library) const
{
    QHash<QString, LibrarySong> by_path;
    for (const auto& entry : library) by_path.insert(entry.song.file_path, entry);
    QList<LibrarySong> rows;
    int index = 0;
    for (const auto& group : groups_)
    {
        const auto hash = cache().value(group.first()).hash;
        const bool exact = std::all_of(group.cbegin(), group.cend(), [&](const auto& path){ return cache().value(path).hash == hash; });
        QString label = QString("第 %1 组 · ").arg(++index);
        if (exact) label += "音频包相同";
        else
        {
            const auto range = std::minmax_element(group.cbegin(), group.cend(), [this](const auto& left, const auto& right)
            {
                return cache().value(left).loudness < cache().value(right).loudness;
            });
            const double difference = cache().value(*range.second).loudness - cache().value(*range.first).loudness;
            label += QString("指纹相似 · 相差 %1 LU · 请试听").arg(difference, 0, 'f', 1);
        }
        int version = 0;
        for (const auto& path : group)
        {
            if (!by_path.contains(path)) continue;
            auto entry = by_path.value(path);
            auto& song = entry.song;
            const auto m = cache().value(path);
            song.album = label;
            song.title = QString("%1 · %2").arg(++version).arg(QFileInfo(path).fileName());
            song.artist = QString("%1 LUFS · %2 · 范围 %3 LU · 峰值 %4 dBFS · 高频 %5 dBFS%6")
                          .arg(m.loudness,0,'f',1).arg(m.bitrate ? QString::number(m.bitrate)+"k" : "未知码率")
                          .arg(m.range,0,'f',1).arg(m.peak,0,'f',1).arg(m.high,0,'f',0).arg(m.errors ? " · 解码提示" : "");
            if (m.peak > 0) song.artist += " · 峰值超限";
            rows.append(entry);
        }
    }
    return rows;
}
