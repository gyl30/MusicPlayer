#include "library_catalog.h"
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
#include <numeric>

library_catalog::library_catalog(library_grouping mode, std::shared_ptr<const track_search> index)
    : mode(mode), index(std::move(index)) {}

bool library_catalog::large()
{
    QSqlQuery query;
    return query.exec("SELECT 1 FROM Songs LIMIT 1 OFFSET 2048") && query.next();
}

std::shared_ptr<library_catalog> library_catalog::read(const QString& file, library_grouping mode,
                                                      std::shared_ptr<const track_search> index)
{
    const auto name = QUuid::createUuid().toString();
    DEFER(QSqlDatabase::removeDatabase(name));
    auto db = QSqlDatabase::addDatabase("QSQLITE", name);
    db.setDatabaseName(file);
    db.setConnectOptions("QSQLITE_OPEN_READONLY");
    if (!db.open()) return {};
    auto result = std::make_shared<library_catalog>(mode, std::move(index));
    QSqlQuery query(db);
    query.setForwardOnly(true);
    if (query.exec("SELECT count(*) FROM Songs") && query.next())
    {
        const auto count = std::clamp(query.value(0).toInt(), 0, 1000000);
        result->rows.reserve(count);
        result->ids.reserve(count);
        result->positions.reserve(count);
    }
    if (!query.exec("SELECT song_id,file_path,file_name,duration_ms,title,artist,album FROM Songs ORDER BY song_id")) return {};
    while (query.next())
    {
        result->append(query.value(0).toLongLong(),
                       {query.value(1).toString(), query.value(2).toString(), qMax<qint64>(0, query.value(3).toLongLong()),
                        query.value(4).toString(), query.value(5).toString(), query.value(6).toString()});
    }
    if (query.lastError().isValid()) return {};
    query.finish();
    result->organize();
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
    item.file_name = song.file_name;
    item.title = song_display_title(song);
    item.artist = song_display_artist(song);
    item.duration_ms = song.duration_ms;
    item.available.reset();
    item.section.clear();
    if (mode == library_grouping::artist) item.section = song.artist.isEmpty() ? QStringLiteral("未知歌手") : song.artist;
    if (mode == library_grouping::album) item.section = song.album.isEmpty() ? QStringLiteral("未知专辑") : song.album;
    item.search = song_search_text(song);
    if (index && index->text(ids.at(pos)) == item.search) item.search = {};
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
    QSet<qint64> seconds;
    for (int pos = 0; pos < rows.size(); ++pos)
    {
        const auto& item = rows.at(pos);
        if (item.duration_ms > 0) seconds.insert(item.duration_ms / 1000);
        auto it = sections.constFind(item.section);
        if (it == sections.cend())
        {
            it = sections.insert(item.section, static_cast<int>(groups.size()));
            groups.append({item.section, {}, {}});
        }
        groups[*it].members.append(pos);
    }
    durations = {QStringLiteral("失效")};
    for (const auto sec : std::as_const(seconds)) durations.insert(format_duration_ms(qMax<qint64>(1, sec * 1000)));
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    const auto unknown = mode == library_grouping::artist ? QStringLiteral("未知歌手") : QStringLiteral("未知专辑");
    std::sort(groups.begin(), groups.end(), [&](const group& a, const group& b)
    {
        if ((a.name == unknown) != (b.name == unknown)) return b.name == unknown;
        return collator.compare(a.name, b.name) < 0;
    });
    for (auto& bucket : groups)
        std::sort(bucket.members.begin(), bucket.members.end(), [&](int left, int right)
        {
            const auto& a = rows.at(left);
            const auto& b = rows.at(right);
            if (const int result = collator.compare(a.title, b.title)) return result < 0;
            if (const int result = collator.compare(a.artist, b.artist)) return result < 0;
            if (const int result = collator.compare(a.file_name, b.file_name)) return result < 0;
            return left < right;
        });
}

const QStringList& library_catalog::paths() const
{
    if (paths_.size() != rows.size())
    {
        paths_.clear();
        paths_.reserve(rows.size());
        for (const auto& bucket : groups)
            for (int pos : bucket.members) paths_.append(rows.at(pos).path);
    }
    return paths_;
}
