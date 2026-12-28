#include "measurement.h"
#include "../playlist_data.h"
#include <QDateTime>
#include <QFileInfo>
#include <QRegularExpression>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <cstring>

bool recording_info::current(const QString& path) const
{
    const QFileInfo file(path);
    return file.isFile() && file.size() == bytes && file.lastModified().toMSecsSinceEpoch() == modified;
}

std::optional<recording_info> recording_info::parse(const QByteArray& log, const QByteArray& fp)
{
    const QString text = QString::fromUtf8(log);
    const auto value = [&](const QString& key, double fallback)
    {
        const auto at = text.lastIndexOf(key);
        if (at < 0) return fallback;
        bool ok = false;
        const double number = text.mid(at + key.size(), 48).simplified().section(' ', 0, 0).toDouble(&ok);
        return ok && std::isfinite(number) ? number : fallback;
    };
    recording_info info;
    info.loudness = value("I:", 1000);
    info.peak = value("Peak:", -120);
    info.range = value("LRA:", 0);
    info.high = value("mean_volume:", -91);
    const QRegularExpression rate(R"(Audio:[^\n]*?([0-9]+) kb/s)");
    info.bitrate = rate.match(text.section("Stream mapping:", 0, 0)).captured(1).toInt();
    info.errors = text.contains("Header missing") || text.contains("Error submitting") || text.contains("Invalid data") ||
                  text.contains("invalid new backstep") || text.contains("Error while decoding");
    info.hash = text.mid(text.lastIndexOf("SHA256=") + 7, 64).toLatin1();
    if (!text.contains("SHA256=") || QByteArray::fromHex(info.hash).size() != 32 || info.loudness == 1000 || fp.size() % 4)
        return std::nullopt;
    info.fingerprint = fp;
    return info;
}

float playback_gain(normalization mode, const QString& path, const QList<Song>& songs, const recording_cache& cache)
{
    if (mode == normalization::off) return 1;
    const auto current = cache.constFind(path);
    if (current == cache.cend() || !current->current(path) || current->peak <= -70) return 1;
    double loudness = current->loudness;
    double peak = current->peak;
    if (mode == normalization::album)
    {
        const auto track = std::find_if(songs.cbegin(), songs.cend(), [&](const Song& t){ return t.file_path == path; });
        if (track != songs.cend() && !track->album.trimmed().isEmpty())
        {
            const QString folder = QFileInfo(path).path();
            double energy = 0, weight = 0;
            for (const auto& song : songs)
            {
                if (song.album != track->album || QFileInfo(song.file_path).path() != folder) continue;
                const auto m = cache.constFind(song.file_path);
                if (m == cache.cend() || m->peak <= -70) continue;
                const double duration = static_cast<double>(qMax<qint64>(1, song.duration_ms));
                energy += duration * std::pow(10., m->loudness / 10.);
                weight += duration;
                peak = qMax(peak, m->peak);
            }
            if (weight > 0) loudness = 10. * std::log10(energy / weight);
        }
    }
    const double db = std::min({-18. - loudness, -1. - peak, 10.});
    return static_cast<float>(std::pow(10., db / 20.));
}

namespace {
struct signature
{
    QString path;
    const recording_info* info;
    QVector<quint32> words;
};

bool similar(const signature& a, const signature& b)
{
    if (a.info->hash == b.info->hash) return true;
    const auto& left = a.words;
    const auto& right = b.words;
    const auto n = qMin(left.size(), right.size());
    if (n < 360 || a.info->peak <= -70 || b.info->peak <= -70 || qAbs(left.size() - right.size()) > qMin<qsizetype>(80, n / 10))
        return false;

    // 用分散的采样点估计前奏偏移，再逐段排除只有副歌相似的录音。
    int best = 90, x = 0, y = 0;
    for (int shift = -64; shift <= 64; ++shift)
    {
        const int i = qMax(0, -shift), j = qMax(0, shift);
        const auto length = qMin(left.size() - i, right.size() - j);
        int diff = 0;
        for (int k = 1; k < 14 && diff < best; ++k)
        {
            const auto at = length * k / 14;
            diff += qPopulationCount(left[i + at] ^ right[j + at]);
        }
        if (diff < best)
        {
            best = diff;
            x = i;
            y = j;
        }
    }
    if (best >= 90) return false;
    const auto length = qMin(left.size() - x, right.size() - y);
    qint64 total = 0;
    for (int k = 0; k < 8; ++k)
    {
        const auto start = k * length / 8, end = (k + 1) * length / 8;
        qint64 diff = 0;
        for (auto p = start; p < end; ++p) diff += qPopulationCount(left[x + p] ^ right[y + p]);
        if (diff * 100 > 32 * (end - start) * 22) return false;
        total += diff;
    }
    return total * 100 <= 32 * length * 12;
}
}

recording_groups match_recordings(const recording_cache& cache)
{
    QVector<signature> tracks;
    for (auto it = cache.cbegin(); it != cache.cend(); ++it)
    {
        const auto& raw = it->fingerprint;
        if (raw.size() % 4) continue;
        QVector<quint32> words(raw.size()/4);
        if (!raw.isEmpty()) std::memcpy(words.data(), raw.constData(), static_cast<size_t>(raw.size()));
        tracks.append({it.key(), &it.value(), std::move(words)});
    }
    std::sort(tracks.begin(), tracks.end(), [](const auto& a, const auto& b)
    {
        return a.words.size() == b.words.size() ? a.path < b.path : a.words.size() < b.words.size();
    });
    QList<QList<const signature*>> groups;
    qsizetype first = 0;
    for (const auto& track : std::as_const(tracks))
    {
        if (QThread::currentThread()->isInterruptionRequested()) return {};
        while (first < groups.size() && groups[first].first()->words.size() + 80 < track.words.size()) ++first;
        auto group = std::find_if(groups.begin() + first, groups.end(), [&](const auto& g)
        {
            return std::all_of(g.cbegin(), g.cend(), [&](const auto* other){ return similar(track, *other); });
        });
        if (group != groups.end()) group->append(&track);
        else groups.append(QList<const signature*>{&track});
    }
    recording_groups results;
    for (const auto& group : std::as_const(groups))
    {
        if (group.size() < 2) continue;
        QStringList paths;
        for (const auto* entry : group) paths << entry->path;
        results.append(paths);
    }
    return results;
}
