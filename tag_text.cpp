#include <QByteArray>
#include <QByteArrayList>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QTextCodec>

#include "tag_text.h"

// ID3v1 的标题、歌手、专辑各占 30 字节，超出部分直接截掉。
constexpr qsizetype kId3v1FieldSize = 30;

// 按 UTF-8 解码。解码器不会把末尾未完成的序列报为错误：前面已有多字节字符时视为截断的 UTF-8，
// 否则更可能是 GBK 汉字或 Latin-1 字母，返回 false。长度恰为 cut_size 且末尾不止一个残留字节时仍视为截断。
static bool decode_utf8(const QByteArray& data, QString& result, qsizetype cut_size = -1)
{
    QStringDecoder utf8(QStringDecoder::Utf8);
    result = utf8(data);
    if (utf8.hasError())
    {
        return false;
    }
    if (result.size() == data.size() || result.toUtf8().size() > result.size() || data.startsWith("\xEF\xBB\xBF"))
    {
        return true;
    }
    return data.size() == cut_size && (static_cast<unsigned char>(data.back()) & 0xC0) == 0x80;
}

// 部分平台的 GBK 转换器不支持单字节欧元。只在字符边界把它转为 GB18030 的双字节形式，
// 跳过双字节字符的尾字节（也可能是 0x80）；四字节字符由两组“高位字节 + 数字”组成。
static QByteArray gb18030_bytes(const QByteArray& data)
{
    if (!data.contains('\x80')) return data;

    QByteArray bytes;
    qsizetype start = 0;
    for (qsizetype i = 0; i < data.size(); ++i)
    {
        const auto lead = static_cast<unsigned char>(data[i]);
        if (lead >= 0x81)
        {
            ++i;
        }
        else if (lead == 0x80)
        {
            bytes.append(data.constData() + start, i - start);
            bytes.append("\xA2\xE3", 2);
            start = i + 1;
        }
    }
    if (!start) return data;
    bytes.append(data.constData() + start, data.size() - start);
    return bytes;
}

// 转换器会静默丢弃结尾不完整的字节，因此用重新编码是否与原字节一致来判断。
static bool decode_gbk(const QByteArray& raw, QString& result)
{
    const QByteArray data = gb18030_bytes(raw);
    for (const char* name : {"GB18030", "GBK"})
    {
        QTextCodec* codec = QTextCodec::codecForName(name);
        if (codec == nullptr)
        {
            continue;
        }
        QTextCodec::ConverterState state;
        result = codec->toUnicode(data.constData(), static_cast<int>(data.size()), &state);
        if (state.invalidChars == 0 && codec->fromUnicode(result) == data)
        {
            if (result.startsWith(QChar::ByteOrderMark))
            {
                result.remove(0, 1);
            }
            return true;
        }
    }
    return false;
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
// data 须已能按 GBK 解码。
static bool looks_like_latin(const QByteArray& data)
{
    for (qsizetype i = 0; i < data.size(); ++i)
    {
        const QChar lead = QLatin1Char(data[i]);
        if (lead.unicode() < 0x80)
        {
            continue;
        }
        if (++i == data.size())
        {
            return lead.isLetter();
        }
        const QChar trail = QLatin1Char(data[i]);
        // GB18030 四字节的第二字节为数字；首字节从 0xA0 起没有对应的汉字，只能是西文与数字交错。
        if (trail.isDigit() && lead.unicode() >= 0xA0)
        {
            i += 2;
            continue;
        }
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
        // 最后一个汉字可能被 ID3v1 切成半个，去掉后其余部分须含有汉字。
        const QByteArray whole = data.chopped(1);
        return data.size() == kId3v1FieldSize && static_cast<unsigned char>(data.back()) >= 0x80 && decode_gbk_tag(whole, result) &&
               result.size() < whole.size();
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

static QString decode_tag_bytes(const char* value, const char* format_name)
{
    if (!value) return {};

    const QByteArray data(value);
    QString text;
    QString gbk_text;
    if (!decode_utf8(data, text, kId3v1FieldSize))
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

QString decode_tag_text(const char* value, const char* format_name)
{
    // 先按原字符判断 ID3 编码，再统一标签的显示和搜索形式。
    return decode_tag_bytes(value, format_name).normalized(QString::NormalizationForm_C);
}

QString decode_text_file(const QByteArray& data)
{
    QString text;
    if (decode_utf8(data, text))
    {
        return text;
    }
    QString gbk_text;
    return decode_gbk(data, gbk_text) ? gbk_text : QString::fromLatin1(data);
}
