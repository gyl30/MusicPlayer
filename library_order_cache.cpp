#include "library_order_cache.h"
#include "search_blocks.h"

#include <QCollator>
#include <QCryptographicHash>
#include <QFile>
#include <QSaveFile>
#include <QUuid>
#include <QSqlError>
#include <cstring>
#include <limits>
#include <algorithm>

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
    QByteArray key = "order-v4/" + QByteArray(qVersion()) + "/" + QCollator().locale().bcp47Name().toUtf8()
                     + "/" + QByteArray::number(int(mode)) + "/" + QByteArray::number(Q_BYTE_ORDER);
    int count = 0;
    while (blocks.next())
    {
        const auto token = blocks.value(1).toByteArray();
        if (++count > 4096 || token.size() != 16) return;
        const auto id = blocks.value(0).toLongLong();
        versions_.insert(id, token);
    }
    if (count && !blocks.lastError().isValid()) format_ = QCryptographicHash::hash(key, QCryptographicHash::Sha256);
}

namespace
{
constexpr int page_size = 4096;

void append_number(QByteArray& out, qsizetype number)
{
    const int value = static_cast<int>(number);
    out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

QByteArray read_file(const QString& path, const QByteArray& format)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.read(format.size()) != format) return {};
    const auto expected = file.read(sizeof(AVAdler));
    const auto bytes = file.read(max_bytes + 1);
    if (bytes.size() > max_bytes || expected != checksum(bytes)) return {};
    return bytes;
}

void write_file(const QString& path, const QByteArray& format, const QByteArray& bytes)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)) return;
    if (file.write(format) == format.size() && file.write(checksum(bytes)) == sizeof(AVAdler) && file.write(bytes) == bytes.size())
        file.commit();
}

QByteArray overlay(const QByteArray& base, QByteArrayView patch)
{
    int size;
    if (!take(patch, &size) || size <= 0 || size > max_bytes) return base;
    QByteArray bytes = base.left(size);
    if (size > bytes.size()) bytes.append(QByteArray(size - bytes.size(), '\0'));
    int previous = -1;
    while (!patch.isEmpty())
    {
        int offset;
        if (!take(patch, &offset) || offset <= previous || offset >= size || offset % page_size != 0) return base;
        if (!take(patch, bytes.data() + offset, std::min(size - offset, page_size))) return base;
        previous = offset;
    }
    return bytes;
}
}

std::shared_ptr<library_catalog> library_order_cache::restore()
{
    if (format_.isEmpty()) return {};
    base_ = read_file(file_, format_);
    if (base_.size() < 16) return {};
    const auto bytes = overlay(base_, read_file(file_ + ".delta", format_ + base_.left(16)));
    if (bytes.size() < 16 || bytes.first(16) != base_.first(16)) return {};
    QByteArrayView data = QByteArrayView(bytes).sliced(16);
    int blocks;
    if (!take(data, &blocks) || blocks <= 0 || blocks > 4096) return {};
    auto missing = versions_;
    for (int i = 0; i < blocks; ++i)
    {
        qint64 number;
        if (!take(data, &number) || data.size() < 16) return {};
        if (missing.take(number) != data.first(16)) dirty_.insert(number);
        data = data.sliced(16);
    }
    for (auto it = missing.cbegin(); it != missing.cend(); ++it) dirty_.insert(it.key());
    if (dirty_.size() * 2 > versions_.size()) return {};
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
    if (dirty_.isEmpty()) return result;
    previous_ = std::move(result);
    return {};
}

std::shared_ptr<library_catalog> library_order_cache::refresh(QSqlDatabase db) const
{
    if (!previous_ || dirty_.size() > 4) return {};
    auto catalog = std::make_shared<library_catalog>(mode_);
    auto& ids = catalog->ids;
    ids.reserve(previous_->ids.size());
    for (auto id : std::as_const(previous_->ids))
        if (!dirty_.contains(id >> search_blocks::shift)) ids.append(id);
    const auto retained = ids.size();

    QSqlQuery rows(db);
    rows.setForwardOnly(true);
    if (!rows.prepare("SELECT song_id,file_name,title,artist,album FROM Songs WHERE song_id BETWEEN ? AND ? ORDER BY song_id")) return {};
    const auto song = [](const QSqlQuery& row)
    {
        return Song{{}, row.value(1).toString(), 0, row.value(2).toString(), row.value(3).toString(), row.value(4).toString()};
    };
    QHash<track_id, Song> changed;
    auto ranges = dirty_.values();
    std::sort(ranges.begin(), ranges.end());
    for (const auto block : std::as_const(ranges))
    {
        if (block < (std::numeric_limits<track_id>::min() >> search_blocks::shift) ||
            block > (std::numeric_limits<track_id>::max() >> search_blocks::shift)) return {};
        const auto start = block * search_blocks::size;
        rows.bindValue(0, start);
        rows.bindValue(1, start + (search_blocks::size - 1));
        if (!rows.exec()) return {};
        while (rows.next())
        {
            const auto id = rows.value(0).toLongLong();
            ids.append(id);
            changed.insert(id, song(rows));
        }
        if (rows.lastError().isValid()) return {};
    }
    std::inplace_merge(ids.begin(), ids.begin() + retained, ids.end());
    if (!rows.prepare("SELECT song_id,file_name,title,artist,album FROM Songs WHERE song_id=?")) return {};
    QHash<int, song_sort_key> keys;
    bool ok = true;
    const auto lookup = [&](int pos) -> song_sort_key
    {
        const auto found = keys.constFind(pos);
        if (found != keys.cend()) return found.value();
        const auto id = ids.at(pos);
        auto value = changed.value(id);
        if (!changed.contains(id))
        {
            rows.bindValue(0, id);
            if (rows.exec() && rows.next()) value = song(rows);
            else ok = false;
        }
        return *keys.insert(pos, {song_display_title(value), song_display_artist(value), value.file_name});
    };
    if (!merge(*catalog, changed, lookup) || !ok) return {};
    return catalog;
}

bool library_order_cache::merge(library_catalog& catalog, const QHash<track_id, Song>& changed,
                                const library_catalog::key_lookup& lookup) const
{
    if (!previous_) return false;
    const auto& old = *previous_;
    QList<int> remap(old.ids.size(), -1);
    QHash<QString, QList<int>> additions;
    int pos = 0;
    for (int i = 0; i < catalog.ids.size(); ++i)
    {
        const auto id = catalog.ids.at(i);
        if (dirty_.contains(id >> search_blocks::shift))
        {
            const auto section = lookup ? library_catalog::section_for(mode_, changed.value(id)) : catalog.rows.at(i).section;
            additions[section].append(i);
            continue;
        }
        while (pos < old.ids.size() && old.ids.at(pos) < id) ++pos;
        if (pos == old.ids.size() || old.ids.at(pos) != id) return false;
        remap[pos++] = i;
    }
    catalog.groups = old.groups;
    for (auto& group : catalog.groups)
    {
        for (auto& member : group.members) member = remap.at(member);
        group.members.removeAll(-1);
    }
    catalog.reorder(QBitArray(catalog.ids.size()), std::move(additions), lookup);
    return true;
}

void library_order_cache::save(const library_catalog& catalog) const
{
    if (format_.isEmpty() || catalog.ids.isEmpty() || catalog.ids.size() > max_songs) return;
    QByteArray bytes = base_.size() >= 16 ? base_.left(16) : QUuid::createUuid().toRfc4122();
    const auto write = [&](const auto* ptr, qsizetype count)
    {
        bytes.append(reinterpret_cast<const char*>(ptr), count * sizeof(*ptr));
    };
    const auto number = [&](qsizetype size) { append_number(bytes, size); };
    number(versions_.size());
    auto keys = versions_.keys();
    std::sort(keys.begin(), keys.end());
    for (auto id : keys)
    {
        write(&id, 1);
        bytes.append(versions_.value(id));
    }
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
    if (base_.size() >= 16)
    {
        QByteArray patch;
        append_number(patch, bytes.size());
        for (int offset = 0; offset < bytes.size(); offset += page_size)
        {
            const auto part = QByteArrayView(bytes).sliced(offset).first(std::min<qsizetype>(page_size, bytes.size() - offset));
            if (offset + part.size() <= base_.size() && part == QByteArrayView(base_).sliced(offset, part.size())) continue;
            append_number(patch, offset);
            patch.append(part.data(), part.size());
        }
        if (patch.size() < bytes.size() / 2)
            return write_file(file_ + ".delta", format_ + base_.left(16), patch);
        bytes.replace(0, 16, QUuid::createUuid().toRfc4122());
    }
    write_file(file_, format_, bytes);
}
