#include "library_order_cache.h"
#include "search_blocks.h"

#include <QCollator>
#include <QCryptographicHash>
#include <QFile>
#include <QSaveFile>
#include <QSqlError>
#include <cstring>

extern "C"
{
#include <libavutil/adler32.h>
}

namespace
{
constexpr int max_songs = 1000000;
constexpr int max_bytes = 64 * 1024 * 1024;

QByteArray checksum(const QByteArray& bytes)
{
    const auto value = av_adler32_update(1, reinterpret_cast<const uint8_t*>(bytes.constData()), bytes.size());
    return QByteArray(reinterpret_cast<const char*>(&value), sizeof(value));
}

template<class T>
bool take(QByteArrayView& data, T* out, qsizetype count = 1)
{
    if (count < 0 || count > data.size() / qsizetype(sizeof(T))) return false;
    const auto bytes = count * sizeof(T);
    std::memcpy(out, data.data(), bytes);
    data = data.sliced(bytes);
    return true;
}
}

library_order_cache::library_order_cache(QSqlDatabase db, library_grouping mode)
    : mode_(mode), file_(db.databaseName() + ".order-" + QString::number(int(mode)))
{
    if (!search_blocks::installed(db)) return;
    QSqlQuery blocks(db);
    blocks.setForwardOnly(true);
    if (!blocks.exec("SELECT id,token FROM SearchBlocks ORDER BY id")) return;
    // 修改显示标题、排序规则或二进制布局时升级版本。块标记与歌曲在同一个读事务中获取。
    QByteArray key = "order-v2/" + QByteArray(qVersion()) + "/" + QCollator().locale().bcp47Name().toUtf8()
                     + "/" + QByteArray::number(int(mode)) + "/" + QByteArray::number(Q_BYTE_ORDER);
    int count = 0;
    while (blocks.next())
    {
        const auto token = blocks.value(1).toByteArray();
        if (++count > 4096 || token.size() != 16) return;
        const auto id = blocks.value(0).toLongLong();
        key.append(reinterpret_cast<const char*>(&id), sizeof(id));
        key.append(token);
    }
    if (count && !blocks.lastError().isValid()) version_ = QCryptographicHash::hash(key, QCryptographicHash::Sha256);
}

std::shared_ptr<library_catalog> library_order_cache::restore() const
{
    QFile file(file_);
    if (version_.isEmpty() || !file.open(QIODevice::ReadOnly) || file.read(version_.size()) != version_) return {};
    const auto expected = file.read(sizeof(AVAdler));
    const auto bytes = file.read(max_bytes + 1);
    if (bytes.size() > max_bytes || expected != checksum(bytes)) return {};
    QByteArrayView data(bytes);
    int size = 0;
    if (!take(data, &size) || size <= 0 || size > max_songs) return {};
    auto result = std::make_shared<library_catalog>(mode_);
    result->ids.resize(size);
    if (!take(data, result->ids.data(), size)) return {};
    for (int i = 1; i < size; ++i)
        if (result->ids.at(i) <= result->ids.at(i - 1)) return {};

    QBitArray seen(size);
    int left = size;
    while (left)
    {
        int length, count;
        if (!take(data, &length) || length < 0 || length > data.size()) return {};
        const auto name = QString::fromUtf8(data.first(length));
        data = data.sliced(length);
        if (!take(data, &count) || count <= 0 || count > left) return {};
        if (mode_ == library_grouping::none ? (length || count != size) : name.isEmpty()) return {};
        auto& group = result->groups.emplaceBack();
        group.name = name;
        group.members.resize(count);
        if (!take(data, group.members.data(), count)) return {};
        for (int pos : std::as_const(group.members))
        {
            if (pos < 0 || pos >= size || seen.testBit(pos)) return {};
            seen.setBit(pos);
        }
        left -= count;
    }
    if (!data.isEmpty()) return {};
    return result;
}

void library_order_cache::save(const library_catalog& catalog) const
{
    if (version_.isEmpty() || catalog.ids.isEmpty() || catalog.ids.size() > max_songs) return;
    QByteArray bytes;
    const auto write = [&](const auto* ptr, qsizetype count)
    {
        bytes.append(reinterpret_cast<const char*>(ptr), count * sizeof(*ptr));
    };
    const auto number = [&](qsizetype size) { const auto value = static_cast<int>(size); write(&value, 1); };
    number(catalog.ids.size());
    write(catalog.ids.constData(), catalog.ids.size());
    for (const auto& group : catalog.groups)
    {
        const auto name = group.name.toUtf8();
        if (name.size() > max_bytes - bytes.size()) return;
        number(name.size());
        bytes.append(name);
        number(group.members.size());
        write(group.members.constData(), group.members.size());
        if (bytes.size() > max_bytes) return;
    }
    QSaveFile file(file_);
    if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)) return;
    if (file.write(version_) == version_.size() && file.write(checksum(bytes)) == sizeof(AVAdler) && file.write(bytes) == bytes.size())
        file.commit();
}
