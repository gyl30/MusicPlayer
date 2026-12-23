#include <QByteArray>
#include <QByteArrayList>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QTextCodec>

#include "tag_text.h"

// 严格按 GBK 解码。转换器会静默丢弃结尾不完整的字节，因此用重新编码是否与原字节一致来判断。
static bool decode_gbk(const QByteArray& data, QString& result)
{
    QTextCodec* codec = QTextCodec::codecForName("GBK");
    if (codec == nullptr)
    {
        return false;
    }
    QTextCodec::ConverterState state;
    result = codec->toUnicode(data.constData(), static_cast<int>(data.size()), &state);
    return state.invalidChars == 0 && codec->fromUnicode(result) == data;
}

// 高位字节是否都成对连续出现，简体中文总是如此。
static bool high_bytes_paired(const QByteArray& data)
{
    qsizetype run = 0;
    for (const char byte : data)
    {
        if (static_cast<unsigned char>(byte) >= 0x80)
        {
            ++run;
        }
        else if (run % 2 != 0)
        {
            return false;
        }
        else
        {
            run = 0;
        }
    }
    return run % 2 == 0;
}

// 字节是否全像西文：高位字节都是 Latin-1 重音字母，且 GBK 第二字节若为 ASCII 也是字母。
static bool looks_like_latin(const QByteArray& data)
{
    for (qsizetype i = 0; i < data.size(); ++i)
    {
        const QChar lead = QLatin1Char(data[i]);
        if (lead.unicode() < 0x80)
        {
            continue;
        }
        const QChar trail = QLatin1Char(data[++i]);
        if (lead.unicode() < 0xC0 || !lead.isLetter() || !trail.isLetter() || (trail.unicode() >= 0x80 && trail.unicode() < 0xC0))
        {
            return false;
        }
    }
    return true;
}

// 标签太短，仅凭能按 GBK 解码不足以认定是中文，还要排除西文重音字母碰巧组成 GBK 的情况。
static bool decode_gbk_tag(const QByteArray& data, QString& result)
{
    if (!decode_gbk(data, result))
    {
        return false;
    }
    const bool paired = high_bytes_paired(data);
    if (looks_like_latin(data))
    {
        // 汉字紧邻小写字母或夹在大写字母之间是西文单词（Canção、CORAÇÃO），“T恤”则不是。
        static const QRegularExpression inside_word("[a-z][^\\x00-\\x7F]|[^\\x00-\\x7F][a-z]|[A-Z][^\\x00-\\x7F]+[A-Z]");
        return paired && !result.contains(inside_word);
    }
    // 第二字节小于 0x80 的繁体字与“符号加 ASCII”（如 Windows-1252 的 Don’t）难以区分，
    // 只接受至少两个字相连且不紧邻字母的文本。
    static const QRegularExpression isolated("(?<![^\\x00-\\x7F])[^\\x00-\\x7F](?![^\\x00-\\x7F])|[A-Za-z][^\\x00-\\x7F]|[^\\x00-\\x7F][A-Za-z]");
    return paired || !result.contains(isolated);
}

static bool may_have_id3(const char* format_name)
{
    static const QByteArrayList formats{"mp3", "aac", "aiff", "wav", "tta", "dsf"};
    return formats.contains(format_name);
}

QString decode_tag_text(const char* value, const char* format_name)
{
    if (!value) return {};

    const QByteArray data(value);
    QStringDecoder utf8(QStringDecoder::Utf8);
    const QString text = utf8(data);
    QString gbk_text;
    if (utf8.hasError())
    {
        return decode_gbk_tag(data, gbk_text) ? gbk_text : QString::fromLatin1(data);
    }
    if (!may_have_id3(format_name)) return text;

    // FFmpeg 把标为 ISO-8859-1 的 ID3 帧逐字节转成 UTF-8，老 MP3 常在其中存放 GBK 中文。
    // 文本全在 Latin-1 范围且含高位字符时，还原原始字节再尝试 GBK。
    bool has_high_byte = false;
    for (const QChar ch : text)
    {
        if (ch.unicode() > 0xFF) return text;
        has_high_byte = has_high_byte || ch.unicode() >= 0x80;
    }
    if (has_high_byte && decode_gbk_tag(text.toLatin1(), gbk_text))
    {
        return gbk_text;
    }
    return text;
}

QString decode_text_file(const QByteArray& data)
{
    QStringDecoder utf8(QStringDecoder::Utf8);
    const QString text = utf8(data);
    if (!utf8.hasError())
    {
        return text;
    }
    QString gbk_text;
    return decode_gbk(data, gbk_text) ? gbk_text : QString::fromLatin1(data);
}
