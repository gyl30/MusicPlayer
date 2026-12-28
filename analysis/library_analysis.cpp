#include "library_analysis.h"
#include "../database_manager.h"
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <memory>

namespace {
constexpr auto mode_key = "playback/normalization";
constexpr int max_output = 4 * 1024 * 1024;
}

library_analysis::library_analysis(database_manager* db, QObject* parent) : QObject(parent), db_(db)
{
    const int saved = QSettings("MusicPlayer", "MusicPlayer").value(mode_key, 0).toInt();
    if (saved >= 0 && saved <= 2) mode_ = static_cast<normalization>(saved);
    QFile profile(":/analysis/ffmpeg.args");
    if (profile.open(QIODevice::ReadOnly | QIODevice::Text))
        arguments_ = QString::fromUtf8(profile.readAll()).split('\n', Qt::SkipEmptyParts);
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

float library_analysis::gain(const QString& path) const { return playback_gain(mode_, path, songs_, cache_); }

QString library_analysis::progress() const
{
    return QString("%1/%2").arg(songs_.size() - pending_.size() - active_.size()).arg(songs_.size());
}

void library_analysis::cancel()
{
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
    if (comparison_)
    {
        comparison_->disconnect(this);
        comparison_->requestInterruption();
        comparison_->wait();
        comparison_->deleteLater();
        comparison_ = nullptr;
    }
}

void library_analysis::start(bool review)
{
    cancel();
    bool ok = false;
    const auto rows = db_->get_library_songs(&ok);
    recording_cache known;
    if (!ok || !db_->load_measurements(known))
    {
        emit finished(review, "无法读取音乐库或分析缓存");
        return;
    }
    groups_.clear();
    songs_.clear();
    cache_.clear();
    for (const auto& row : rows)
    {
        songs_.append(row.song);
        const auto& path = row.song.file_path;
        const auto entry = known.constFind(path);
        if (entry != known.cend() && entry->current(path)) cache_.insert(path, entry.value());
        else pending_.enqueue(path);
    }
    emit updated();
    if (songs_.isEmpty())
    {
        if (review) emit finished(true, "音乐库里还没有歌曲");
        return;
    }
    program_ = QStandardPaths::findExecutable("ffmpeg");
    if (!pending_.isEmpty() && (program_.isEmpty() || !arguments_.contains("{input}")))
    {
        emit finished(review, "未找到分析程序，请安装支持 Chromaprint 的 FFmpeg");
        return;
    }
    busy_ = true;
    review_ = review;
    failed_ = 0;
    pump();
}

void library_analysis::launch(const QString& path)
{
    const QFileInfo file(path);
    const auto bytes = file.size();
    const auto modified = file.lastModified().toMSecsSinceEpoch();
    if (!file.isFile()) { ++failed_; return; }
    auto* process = new QProcess(this);
    active_.insert(process);
    auto args = arguments_;
    args[args.indexOf("{input}")] = file.absoluteFilePath();
    const auto complete = [this, process, path, bytes, modified](bool ok)
    {
        if (!active_.remove(process)) return;
        auto m = ok ? recording_info::parse(process->readAllStandardError(), process->readAllStandardOutput()) : std::nullopt;
        process->deleteLater();
        if (m)
        {
            m->modified = modified;
            m->bytes = bytes;
        }
        if (m && m->current(path) && db_->store_measurement(path, *m))
        {
            cache_.insert(path, *m);
            emit updated();
        }
        else ++failed_;
        QTimer::singleShot(0, this, &library_analysis::pump);
    };
    connect(process, &QProcess::finished, this, [complete](int code, QProcess::ExitStatus status)
    {
        complete(code == 0 && status == QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this, [complete](QProcess::ProcessError error)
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
    if (!busy_ || comparison_) return;
    while (!pending_.isEmpty() && active_.size() < 3) launch(pending_.dequeue());
    if (!active_.isEmpty())
    {
        emit progress_changed("分析 " + progress());
        return;
    }
    emit progress_changed("正在比对指纹…");
    if (!review_ || cache_.size() < 2) { finish(); return; }
    auto result = std::make_shared<recording_groups>();
    comparison_ = QThread::create([known = cache_, result] { *result = match_recordings(known); });
    connect(comparison_, &QThread::finished, this, [this, result, worker = comparison_]
    {
        if (comparison_ != worker) return;
        comparison_ = nullptr;
        worker->deleteLater();
        groups_ = std::move(*result);
        finish();
    });
    comparison_->start(QThread::LowPriority);
}

void library_analysis::finish()
{
    const bool review = review_;
    busy_ = review_ = false;
    QString message = QString("已分析 %1 首").arg(cache_.size());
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
    if (group == groups_.end() || !cache_.value(keep).current(keep) || !cache_.value(remove).current(remove)) return false;
    QList<qint64> affected;
    if (!db_->merge_recordings(keep, remove, affected)) return false;
    group->removeAll(remove);
    if (group->size() < 2) groups_.erase(group);
    cache_.remove(remove);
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
        const auto hash = cache_.value(group.first()).hash;
        const bool exact = std::all_of(group.cbegin(), group.cend(), [&](const auto& path){ return cache_.value(path).hash == hash; });
        QString label = QString("第 %1 组 · ").arg(++index);
        if (exact) label += "音频包相同";
        else
        {
            const auto range = std::minmax_element(group.cbegin(), group.cend(), [this](const auto& left, const auto& right)
            {
                return cache_.value(left).loudness < cache_.value(right).loudness;
            });
            const double difference = cache_.value(*range.second).loudness - cache_.value(*range.first).loudness;
            label += QString("指纹相似 · 相差 %1 LU · 请试听").arg(difference, 0, 'f', 1);
        }
        int version = 0;
        for (const auto& path : group)
        {
            if (!by_path.contains(path)) continue;
            auto entry = by_path.value(path);
            auto& song = entry.song;
            const auto m = cache_.value(path);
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
