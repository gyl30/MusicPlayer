#include "library_catalog.h"
#include "library_order_cache.h"
#include "playlist_catalog.h"
#include "scoped_exit.h"
#include "song_delegate.h"
#include "song_text.h"
#include "track_store.h"

#include <QCollator>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>
#include <vector>
#include <limits>

library_catalog::library_catalog(library_grouping mode, std::shared_ptr<const track_search> index)
    : mode(mode), index(std::move(index)) {}

bool library_catalog::large()
{
    QSqlQuery query;
    return query.exec("SELECT 1 FROM Songs LIMIT 1 OFFSET 2048") && query.next();
}

std::shared_ptr<library_catalog> library_catalog::read(const QString& file, library_grouping mode,
                                                      std::shared_ptr<const track_search> index, preview_callback preview,
                                                      detail level)
{
    const auto name = QUuid::createUuid().toString();
    DEFER(QSqlDatabase::removeDatabase(name));
    auto db = QSqlDatabase::addDatabase("QSQLITE", name);
    db.setDatabaseName(file);
    db.setConnectOptions("QSQLITE_OPEN_READONLY");
    if (!db.open() || !db.transaction()) return {};
    library_order_cache cache(db, mode);
    const auto order = cache.restore();
    if (level == detail::order_only)
    {
        if (order) return order;
        if (auto updated = cache.refresh(db))
        {
            if (!db.commit()) return {};
            cache.save(*updated);
            return updated;
        }
    }
    if (order && preview) preview(std::make_shared<library_catalog>(*order));
    auto result = std::make_shared<library_catalog>(mode, std::move(index));
    QSqlQuery query(db);
    query.setForwardOnly(true);
    if (query.exec("SELECT count(*) FROM Songs") && query.next())
    {
        const auto count = std::clamp(query.value(0).toInt(), 0, 1000000);
        result->rows.reserve(count);
        result->ids.reserve(count);
        if (level == detail::full) result->positions.reserve(count);
    }
    const bool compact = level == detail::order_only;
    if (!query.exec(compact ? "SELECT song_id,file_name,title,artist,album FROM Songs ORDER BY song_id" :
                             "SELECT song_id,file_name,title,artist,album,file_path,duration_ms FROM Songs ORDER BY song_id")) return {};
    while (query.next())
    {
        const auto id = query.value(0).toLongLong();
        Song song{{}, query.value(1).toString(), 0, query.value(2).toString(), query.value(3).toString(), {}};
        if (!compact || mode == library_grouping::album) song.album = query.value(4).toString();
        if (compact)
        {
            result->ids.append(id);
            auto& row = result->rows.emplaceBack();
            row.key = {song_display_title(song), song_display_artist(song), song.file_name};
            row.section = section_for(mode, song);
        }
        else
        {
            song.file_path = query.value(5).toString();
            song.duration_ms = qMax<qint64>(0, query.value(6).toLongLong());
            result->append(id, song);
        }
    }
    if (query.lastError().isValid()) return {};
    query.finish();
    if (!db.commit()) return {};
    if (order && order->ids == result->ids) result->groups = std::move(order->groups);
    else
    {
        if (!cache.merge(*result)) result->organize();
        cache.save(*result);
    }
    if (compact) result->rows = {};
    return result;
}

void library_catalog::append(track_id id, const Song& song)
{
    const int pos = static_cast<int>(rows.size());
    positions.insert(song.file_path, pos);
    ids.append(id);
    rows.emplaceBack();
    assign(pos, song);
}

void library_catalog::assign(int pos, const Song& song)
{
    auto& item = rows[pos];
    item.path = song.file_path;
    item.key = {song_display_title(song), song_display_artist(song), song.file_name};
    if (item.duration_ms != song.duration_ms)
    {
        auto label = [](qint64 seconds) { return format_duration_ms(qMax<qint64>(1, seconds * 1000)); };
        if (item.duration_ms > 0 && --seconds_[item.duration_ms / 1000] == 0)
        {
            seconds_.remove(item.duration_ms / 1000);
            durations.remove(label(item.duration_ms / 1000));
        }
        if (song.duration_ms > 0 && ++seconds_[song.duration_ms / 1000] == 1)
            durations.insert(label(song.duration_ms / 1000));
    }
    item.duration_ms = song.duration_ms;
    item.section = section_for(mode, song);
    item.search = song_search_text(song);
    if (index && index->text(ids.at(pos)) == item.search) item.search = {};
}

QString library_catalog::section_for(library_grouping mode, const Song& song)
{
    if (mode == library_grouping::artist) return song.artist.isEmpty() ? QStringLiteral("未知歌手") : song.artist;
    if (mode == library_grouping::album) return song.album.isEmpty() ? QStringLiteral("未知专辑") : song.album;
    return {};
}

QStringView library_catalog::search_text(int pos) const
{
    const auto& item = rows.at(pos);
    return index && item.search.isNull() ? index->text(ids.at(pos)) : QStringView(item.search);
}

void library_catalog::organize()
{
    paths_.clear();
    groups.clear();
    QHash<QString, int> sections;
    for (int pos = 0; pos < rows.size(); ++pos)
    {
        const auto& item = rows.at(pos);
        auto it = sections.constFind(item.section);
        if (it == sections.cend())
        {
            it = sections.insert(item.section, static_cast<int>(groups.size()));
            groups.append(group{item.section, {}, {}});
        }
        groups[*it].members.append(pos);
    }
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    sort_groups(collator);
    for (auto& bucket : groups) sort_members(bucket.members, collator);
}

void library_catalog::sort_members(QList<int>& members, const QCollator& collator) const
{
    const auto before = [&](int a, int b) { return less(a, b, collator); };
    const auto sorted = [&] { return std::is_sorted(members.cbegin(), members.cend(), before); };
    if (sorted()) return;

    // Qt 6.2 的 C 区域排序键忽略了不区分大小写的设置。
    if (members.size() >= 1024 && collator.locale().language() != QLocale::C)
    {
        struct keyed_row
        {
            int pos;
            QCollatorSortKey title;
        };
        std::vector<keyed_row> keys;
        keys.reserve(members.size());
        for (int pos : std::as_const(members))
            keys.push_back({pos, collator.sortKey(rows.at(pos).key.title)});
        std::sort(keys.begin(), keys.end(), [&](const keyed_row& a, const keyed_row& b)
        {
            if (const int result = a.title.compare(b.title)) return result < 0;
            return before(a.pos, b.pos);
        });
        std::transform(keys.cbegin(), keys.cend(), members.begin(), [](const keyed_row& item) { return item.pos; });
        if (sorted()) return;
    }
    std::stable_sort(members.begin(), members.end(), before);
}

bool library_catalog::less(int left, int right, const QCollator& collator) const
{
    if (const int result = rows.at(left).key.compare(rows.at(right).key, collator)) return result < 0;
    return left < right;
}

void library_catalog::sort_groups(const QCollator& collator)
{
    const auto unknown = mode == library_grouping::artist ? QStringLiteral("未知歌手") : QStringLiteral("未知专辑");
    std::sort(groups.begin(), groups.end(), [&](const group& a, const group& b)
    {
        if ((a.name == unknown) != (b.name == unknown)) return b.name == unknown;
        if (const int result = collator.compare(a.name, b.name)) return result < 0;
        return a.name < b.name;
    });
}

void library_catalog::reorder(const QBitArray& changed, QHash<QString, QList<int>> additions, const key_lookup& lookup)
{
    paths_.clear();
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    const auto before = [&](int a, int b)
    {
        if (!lookup) return less(a, b, collator);
        const int result = lookup(a).compare(lookup(b), collator);
        return result ? result < 0 : a < b;
    };
    for (auto& bucket : groups)
    {
        if (!additions.contains(bucket.name)) continue;
        auto moved = additions.take(bucket.name);
        auto& members = bucket.members;
        bucket.hits.clear();
        members.removeIf([&](int pos) { return changed.testBit(pos); });
        if (moved.isEmpty()) continue;
        std::sort(moved.begin(), moved.end(), before);
        // 已有成员仍有序。小批更新按区间复制，避免逐首重新比较整个歌单。
        QList<int> merged(members.size() + moved.size());
        auto out = merged.begin();
        auto first = members.cbegin();
        for (int pos : std::as_const(moved))
        {
            const auto end = std::lower_bound(first, members.cend(), pos, before);
            out = std::copy(first, end, out);
            *out++ = pos;
            first = end;
        }
        std::copy(first, members.cend(), out);
        members = std::move(merged);
    }
    groups.removeIf([](const group& bucket) { return bucket.members.isEmpty(); });
    for (auto it = additions.begin(); it != additions.end(); ++it)
    {
        std::sort(it->begin(), it->end(), before);
        groups.append({it.key(), std::move(it.value()), {}});
    }
    if (!additions.isEmpty()) sort_groups(collator);
}

bool library_catalog::apply(const library_changes& changes)
{
    QHash<int, Song> replacements;
    for (auto it = changes.renamed.cbegin(); it != changes.renamed.cend(); ++it)
    {
        const int pos = positions.value(it.key(), -1);
        if (pos < 0 || positions.contains(it.value())) return false;
        const auto song = playlist_catalog::read(ids.at(pos));
        if (!song || song->file_path != it.value()) return false;
        replacements.insert(pos, *song);
    }
    QList<Song> inserted;
    for (const auto id : changes.added)
    {
        const auto song = playlist_catalog::read(id);
        if (!song || positions.contains(song->file_path)) return false;
        inserted.append(*song);
    }
    auto last = ids.isEmpty() ? std::numeric_limits<track_id>::min() : ids.last();
    for (auto id : changes.added)
    {
        if (id <= last) return false;
        last = id;
    }
    const bool loaded = !eager.isEmpty() || ids.isEmpty();
    QBitArray changed(ids.size() + inserted.size());
    QHash<QString, QList<int>> additions;
    for (const auto& path : changes.removed)
    {
        const int pos = positions.value(path, -1);
        if (pos < 0 || replacements.contains(pos)) return false;
        changed.setBit(pos);
    }
    for (auto it = replacements.cbegin(); it != replacements.cend(); ++it)
    {
        const int pos = it.key();
        additions[rows.at(pos).section];
        changed.setBit(pos);
        positions.remove(rows.at(pos).path);
        positions.insert(it->file_path, pos);
        assign(pos, *it);
        if (loaded) eager[pos] = *it;
        additions[rows.at(pos).section].append(pos);
    }
    for (int i = 0; i < inserted.size(); ++i)
    {
        const int pos = static_cast<int>(rows.size());
        append(changes.added.at(i), inserted.at(i));
        if (loaded) eager.append(inserted.at(i));
        additions[rows.last().section].append(pos);
    }
    for (const auto& path : changes.removed) additions[rows.at(positions.value(path)).section];
    reorder(changed, std::move(additions));
    if (changes.removed.isEmpty()) return true;

    QList<int> remap(ids.size());
    int next = 0;
    for (int pos = 0; pos < ids.size(); ++pos)
    {
        if (changed.testBit(pos) && !replacements.contains(pos))
        {
            positions.remove(rows.at(pos).path);
            assign(pos, {});
            continue;
        }
        if (next != pos)
        {
            rows[next] = std::move(rows[pos]);
            ids[next] = ids.at(pos);
            if (loaded) eager[next] = std::move(eager[pos]);
            positions[rows.at(next).path] = next;
        }
        remap[pos] = next++;
    }
    rows.resize(next);
    ids.resize(next);
    if (loaded) eager.resize(next);
    for (auto& bucket : groups)
    {
        bucket.hits.clear();
        for (auto& pos : bucket.members) pos = remap.at(pos);
    }
    return true;
}

const QStringList& library_catalog::paths() const
{
    if (rows.isEmpty() && indexed_paths.isEmpty()) return paths_;
    if (paths_.size() != ids.size())
    {
        paths_.clear();
        paths_.reserve(ids.size());
        for (const auto& bucket : groups)
            for (int pos : bucket.members) paths_.append(indexed_paths.isEmpty() ? rows.at(pos).path : indexed_paths.at(pos));
    }
    return paths_;
}
