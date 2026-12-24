#include <QRegularExpression>
#include <QRegularExpressionMatchIterator>
#include <algorithm>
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

    const QRegularExpression time_tag_regex(R"(\[(\d+):(\d{2})(?:[.:](\d{2,3}))?\])");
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
        QString text;
        qsizetype last_match_end_pos = 0;

        while (it.hasNext())
        {
            QRegularExpressionMatch match = it.next();
            // 行首连续的标签表示整行重复，文字之后的标签是逐字时间，只去掉标签。
            if (!timestamps_ms.isEmpty())
            {
                text += line.mid(last_match_end_pos, match.capturedStart() - last_match_end_pos);
            }
            last_match_end_pos = match.capturedEnd();
            if (!QStringView(text).trimmed().isEmpty())
            {
                continue;
            }

            qint64 minutes = parse_bounded(match.captured(1), kMaxMinutes);
            qint64 seconds = match.captured(2).toLongLong();
            qint64 milliseconds = 0;

            if (match.capturedLength(3) > 0)
            {
                milliseconds = match.captured(3).toLongLong();
                if (match.capturedLength(3) == 2)
                {
                    milliseconds *= 10;
                }
            }

            qint64 total_ms = (minutes * 60 * 1000) + (seconds * 1000) + milliseconds;
            timestamps_ms.append(total_ms);
        }

        if (!timestamps_ms.isEmpty())
        {
            text = (text + line.mid(last_match_end_pos)).trimmed();
            for (qint64 ts : timestamps_ms)
            {
                parsed_lyrics.append({ts, text});
            }
        }
    }

    // LRC 的正 offset 表示歌词提前显示。
    for (LyricLine& lyric : parsed_lyrics)
    {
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
