#include <QRegularExpression>
#include <QRegularExpressionMatchIterator>
#include <algorithm>
#include <QTextBoundaryFinder>
#include "log.h"
#include "lyrics_parser.h"

// 时间上限 1000 小时，避免异常数字在换算时溢出。
constexpr qint64 kMaxMinutes = 60000;
constexpr qint64 kMaxOffsetMs = kMaxMinutes * 60 * 1000;

// 超出 64 位整数的数字同样取上限。
static qint64 parse_bounded(const QString& number, qint64 limit)
{
    bool ok = false;
    const qint64 value = number.toLongLong(&ok);
    if (!ok)
    {
        return number.startsWith('-') ? -limit : limit;
    }
    return qBound(-limit, value, limit);
}

QList<LyricLine> lyrics_parser::parse(const QString& raw_lyrics)
{
    QList<LyricLine> parsed_lyrics;
    if (raw_lyrics.isEmpty())
    {
        return parsed_lyrics;
    }

    const QRegularExpression time_tag_regex(R"((\[|<)(\d+):(\d{2})(?:[.:](\d{2,3}))?([>\]]))");
    const QRegularExpression offset_tag_regex(R"(^\s*\[offset:\s*([+-]?\d+)\s*\])", QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression newline_regex("[\r\n]");
    const QStringList lines = raw_lyrics.split(newline_regex);
    qint64 offset_ms = 0;

    for (const QString& line : lines)
    {
        const QRegularExpressionMatch offset_match = offset_tag_regex.match(line);
        if (offset_match.hasMatch())
        {
            offset_ms = parse_bounded(offset_match.captured(1), kMaxOffsetMs);
            continue;
        }

        QRegularExpressionMatchIterator it = time_tag_regex.globalMatch(line);
        QList<qint64> timestamps_ms;
        QList<LyricCue> cues;
        QString text;
        qsizetype last_end = 0;
        while (it.hasNext())
        {
            const auto match = it.next();
            const bool inline_tag = match.captured(1) == "<";
            if (inline_tag != (match.captured(5) == ">") || (inline_tag && timestamps_ms.isEmpty())) continue;
            if (last_end != 0)
            {
                auto part = QStringView(line).mid(last_end, match.capturedStart() - last_end);
                if (text.isEmpty())
                {
                    while (!part.isEmpty() && part.front().isSpace()) part = part.mid(1);
                }
                text += part;
            }
            last_end = match.capturedEnd();
            const qint64 ms = parse_bounded(match.captured(2), kMaxMinutes) * 60000 + match.captured(3).toInt() * 1000 +
                              match.captured(4).toInt() * (match.capturedLength(4) == 2 ? 10 : 1);
            if (!inline_tag && text.isEmpty())
            {
                timestamps_ms.append(ms);
            }
            else if (ms >= (cues.isEmpty() ? timestamps_ms.first() : cues.last().ms))
            {
                if (!cues.isEmpty() && cues.last().offset == text.size()) cues.removeLast();
                cues.append({ms, text.size()});
            }
        }
        if (timestamps_ms.isEmpty()) continue;
        text = (text + line.mid(last_end)).trimmed();
        // 时间点相对首次演唱保存，副歌重复时共用同一份逐字节奏。
        for (auto& cue : cues) cue.ms -= timestamps_ms.first();
        for (qint64 ts : timestamps_ms) parsed_lyrics.append({ts, text, cues});
    }

    // LRC 的正 offset 表示歌词提前显示。
    for (LyricLine& lyric : parsed_lyrics)
    {
        lyric.clipped_ms = qMax<qint64>(0, offset_ms - lyric.timestamp_ms);
        lyric.timestamp_ms = qMax<qint64>(0, lyric.timestamp_ms - offset_ms);
    }

    // 双语歌词的原文和译文时间戳相同，须保持文件中的先后。
    std::stable_sort(
        parsed_lyrics.begin(), parsed_lyrics.end(), [](const LyricLine& a, const LyricLine& b) { return a.timestamp_ms < b.timestamp_ms; });

    if (parsed_lyrics.isEmpty() && !raw_lyrics.trimmed().isEmpty())
    {
        LOG_INFO("LRC解析未产生带时间的歌词");
    }

    return parsed_lyrics;
}

// 只展开当前行，按字素边界切分，避免拆开组合音标和表情。
QList<LyricCue> lyrics_parser::highlights(const LyricLine& line, qint64 end_ms)
{
    QList<LyricCue> result;
    QTextBoundaryFinder chars(QTextBoundaryFinder::Grapheme, line.text);
    const auto origin = line.timestamp_ms - line.clipped_ms;
    qint64 start = origin;
    qsizetype from = 0;
    for (qsizetype i = 0; i <= line.cues.size(); ++i)
    {
        const bool last = i == line.cues.size();
        const auto limit = last ? line.text.size() : qMin(line.cues[i].offset, line.text.size());
        const auto first = result.size();
        while (from < limit)
        {
            const auto next = chars.toNextBoundary();
            if (next < 0) break;
            if (!line.text.at(from).isSpace()) result.append({start, next});
            from = next;
        }
        const auto count = result.size() - first;
        const auto stop = last ? qMin(end_ms, start + count * 420) : origin + line.cues[i].ms;
        for (qsizetype n = 0; n < count; ++n)
        {
            result[first + n].ms = qMax<qint64>(0, start + qMax<qint64>(0, stop - start) * n / count);
        }
        start = stop;
    }
    return result;
}
