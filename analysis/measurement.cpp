#include "measurement.h"
#include <QDateTime>
#include <QFileInfo>
#include <QRegularExpression>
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

void normalization_index::add(const QString& path, const QString& album, qint64 duration_ms, recording_info info)
{
    if (tracks_.contains(path)) remove(path);
    if (info.peak > -70 && !album.trimmed().isEmpty())
    {
        const album_key key{QFileInfo(path).path(), album};
        auto& summary = albums_[key];
        const double duration = static_cast<double>(qMax<qint64>(1, duration_ms));
        summary.energy += duration * std::pow(10., info.loudness / 10.);
        summary.weight += duration;
        summary.peak = qMax(summary.peak, info.peak);
        summary.members.insert(path, duration);
        membership_.insert(path, key);
    }
    tracks_.insert(path, std::move(info));
}

void normalization_index::remove(const QString& path)
{
    tracks_.remove(path);
    const auto group = albums_.find(membership_.take(path));
    if (group == albums_.end()) return;
    group->members.remove(path);
    if (group->members.isEmpty())
    {
        albums_.erase(group);
        return;
    }
    group->energy = group->weight = 0;
    group->peak = -70;
    for (auto it = group->members.cbegin(); it != group->members.cend(); ++it)
    {
        const auto m = tracks_.constFind(it.key());
        group->energy += it.value() * std::pow(10., m->loudness / 10.);
        group->weight += it.value();
        group->peak = qMax(group->peak, m->peak);
    }
}

bool normalization_index::affects(normalization mode, const QString& current, const QString& changed) const
{
    if (mode == normalization::off) return false;
    if (current == changed) return true;
    if (mode != normalization::album) return false;
    const auto key = membership_.constFind(current);
    return key != membership_.cend() && *key == membership_.value(changed);
}

float normalization_index::gain(normalization mode, const QString& path) const
{
    if (mode == normalization::off) return 1;
    const auto current = tracks_.constFind(path);
    if (current == tracks_.cend() || !current->current(path) || current->peak <= -70) return 1;
    double loudness = current->loudness;
    double peak = current->peak;
    if (mode == normalization::album)
    {
        const auto album = albums_.constFind(membership_.value(path));
        if (album != albums_.cend())
        {
            loudness = 10. * std::log10(album->energy / album->weight);
            peak = album->peak;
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

recording_groups match_recordings(const recording_cache& cache, const std::function<bool()>& cancelled)
{
    QVector<signature> tracks;
    for (auto it = cache.cbegin(); it != cache.cend(); ++it)
    {
        if (cancelled && cancelled()) return {};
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
    struct group
    {
        QList<const signature*> members;
        bool identical = true;
    };
    QList<group> groups;
    QHash<QByteArray, QList<qsizetype>> by_hash;
    QList<qsizetype> audible;
    for (const auto& track : std::as_const(tracks))
    {
        if (cancelled && cancelled()) return {};
        const auto n = track.words.size();
        const bool comparable = n >= 360 && track.info->peak > -70;
        auto& exact = by_hash[track.info->hash];
        qsizetype match = groups.size();
        const auto search = [&](const QList<qsizetype>& candidates, qsizetype min_words)
        {
            const auto first = std::lower_bound(candidates.cbegin(), candidates.cend(), min_words, [&](qsizetype i, qsizetype words)
            {
                return groups.at(i).members.first()->words.size() < words;
            });
            for (auto it = first; it != candidates.cend() && *it < match; ++it)
            {
                if (cancelled && cancelled()) return;
                const auto& candidate = groups.at(*it);
                const auto& members = candidate.members;
                if ((candidate.identical && track.info->hash == members.first()->info->hash) ||
                    std::all_of(members.cbegin(), members.cend(), [&](const auto* other) { return similar(track, *other); }))
                {
                    match = *it;
                    break;
                }
            }
        };
        // 首成员决定候选范围。保留原来的首个匹配组和组内逐一验证，
        // 长度为 m 的较短指纹须满足 n - m <= m / 10，即 m >= n - n / 11。
        search(exact, n - 80);
        if (comparable) search(audible, qMax(n - 80, n - n / 11));
        if (match == groups.size())
        {
            exact.append(match);
            if (comparable) audible.append(match);
            groups.append({{&track}, true});
        }
        else
        {
            auto& candidate = groups[match];
            candidate.identical &= track.info->hash == candidate.members.first()->info->hash;
            candidate.members.append(&track);
        }
    }
    recording_groups results;
    for (const auto& group : std::as_const(groups))
    {
        if (group.members.size() < 2) continue;
        QStringList paths;
        for (const auto* entry : group.members) paths << entry->path;
        results.append(paths);
    }
    return results;
}
