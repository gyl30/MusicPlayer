#include "track_store.h"
#include "playlist_catalog.h"
#include "track_paths.h"
#include "library_catalog.h"
#include "search_blocks.h"
#include "song_text.h"

#include <QDir>
#include <QSqlError>
#include <QTemporaryFile>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <filesystem>
#include <limits>

extern "C"
{
#include <libavutil/adler32.h>
}

namespace
{
constexpr qint64 max_cache_bytes = 128 * 1024 * 1024;
constexpr auto select_text = R"(
    SELECT song_id, file_name || char(10) || COALESCE(title,'') || char(10) ||
           COALESCE(artist,'') || char(10) || COALESCE(album,'') FROM Songs
)";

track_id block_number(track_id id) { return id >> search_blocks::shift; }
}

void track_search::block::append(track_id id, const QString& value)
{
    if (offsets.isEmpty()) first = id;
    while (offsets.size() <= id - first) offsets.append(text.size());
    text.append(value);
    offsets.append(text.size());
}

qint64 track_search::block::bytes() const
{
    return token.size() + 3 * sizeof(quint64) + offsets.size() * sizeof(qsizetype) + text.size() * sizeof(QChar);
}

quint64 track_search::block::checksum() const
{
    const auto checksum = av_adler32_update(1, reinterpret_cast<const uint8_t*>(&first), sizeof(first));
    const auto index = av_adler32_update(checksum, reinterpret_cast<const uint8_t*>(offsets.constData()),
                                         offsets.size() * sizeof(qsizetype));
    return av_adler32_update(index, reinterpret_cast<const uint8_t*>(text.constData()), text.size() * sizeof(QChar));
}

void track_search::block::save(const QString& file) const
{
    QTemporaryFile out(file + ".XXXXXX");
    if (!out.open()) return;
    const quint64 header[] = {quint64(first), quint64(offsets.size()), checksum()};
    const auto write = [&out](const auto& values)
    {
        const qint64 bytes = values.size() * sizeof(*values.constData());
        return out.write(reinterpret_cast<const char*>(values.constData()), bytes) == bytes;
    };
    if (!write(token) || out.write(reinterpret_cast<const char*>(header), sizeof(header)) != sizeof(header) ||
        !write(offsets) || !write(text) || !out.flush()) return;
    const auto path = out.fileName();
    out.close();
    std::error_code error;
    std::filesystem::rename(QFile(path).filesystemFileName(), QFile(file).filesystemFileName(), error);
    if (!error) out.setAutoRemove(false);
}

bool track_search::block::restore(const QString& file, qint64 budget)
{
    QFile in(file);
    quint64 header[3];
    if (!in.open(QIODevice::ReadOnly) || in.size() > budget || in.read(token.size()) != token ||
        in.read(reinterpret_cast<char*>(header), sizeof(header)) != sizeof(header)) return false;
    const auto start = static_cast<track_id>(header[0]);
    if (block_number(start) != block_number(first) || header[1] > search_blocks::size + 1) return false;
    const auto count = static_cast<qsizetype>(header[1]);
    const qint64 bytes = in.size() - in.pos() - qint64(count * sizeof(qsizetype));
    if (bytes < 0 || bytes % sizeof(QChar)) return false;
    const auto read = [&in](auto& values, qsizetype count)
    {
        values.resize(count);
        const qint64 n = count * sizeof(*values.data());
        return in.read(reinterpret_cast<char*>(values.data()), n) == n;
    };
    first = start;
    if (!read(offsets, count) || !read(text, bytes / sizeof(QChar)) ||
        (count && (offsets.first() != 0 || offsets.last() != text.size())) ||
        !std::is_sorted(offsets.cbegin(), offsets.cend()) || checksum() != header[2]) return false;
    return true;
}

std::shared_ptr<const track_search> track_search::read(QSqlDatabase db, QThreadPool* writer, const track_search* previous)
{
    auto index = std::make_shared<track_search>();
    QSqlQuery query(db);
    query.setForwardOnly(true);
    QSqlQuery versions(db);
    versions.setForwardOnly(true);
    if (!writer || !search_blocks::installed(db) ||
        !versions.exec("SELECT id,token FROM SearchBlocks WHERE (SELECT count(*) FROM SearchBlocks)<=4096 ORDER BY id") ||
        !versions.next())
    {
        if (!query.exec(QString(select_text) + " ORDER BY song_id")) return {};
        while (query.next())
        {
            const auto id = query.value(0).toLongLong();
            auto& blocks = index->blocks_;
            if (blocks.isEmpty() || block_number(blocks.last().first) != block_number(id)) blocks.append(block{});
            blocks.last().append(id, normalize_display_text(query.value(1).toString()));
        }
        return query.lastError().isValid() ? nullptr : index;
    }

    if (!query.prepare(QString(select_text) + " WHERE song_id BETWEEN ? AND ? ORDER BY song_id")) return {};
    const QDir directory(db.databaseName() + ".search-v2");
    QList<std::pair<QString, block>> dirty;
    qint64 budget = max_cache_bytes;
    do
    {
        const auto number = versions.value(0).toLongLong();
        const auto token = versions.value(1).toByteArray();
        if (token.size() != 16 || number < block_number(std::numeric_limits<track_id>::min()) ||
            number > block_number(std::numeric_limits<track_id>::max()))
            return read(db);
        const auto* cached = previous ? previous->find_block(number) : nullptr;
        if (cached && cached->token == token)
        {
            index->blocks_.append(*cached);
            budget -= cached->bytes();
            continue;
        }
        const auto start = number * search_blocks::size;
        const auto file = directory.filePath(QString::number(number));
        block part(start, token);
        if (!part.restore(file, budget))
        {
            part = block(start, token);
            query.bindValue(0, start);
            query.bindValue(1, start + (search_blocks::size - 1));
            if (!query.exec()) return {};
            while (query.next()) part.append(query.value(0).toLongLong(), normalize_display_text(query.value(1).toString()));
            if (query.lastError().isValid()) return {};
            part.text.squeeze();
            part.offsets.squeeze();
            if (part.bytes() <= budget) dirty.append({file, part});
        }
        budget -= part.bytes();
        index->blocks_.append(std::move(part));
    } while (versions.next());
    if (versions.lastError().isValid()) return {};
    if (dirty.isEmpty()) return index;
    writer->start([directory, dirty = std::move(dirty)]
    {
        if (!directory.mkpath(".")) return;
        for (const auto& [file, part] : dirty) part.save(file);
    });
    return index;
}

const track_search::block* track_search::find_block(track_id number) const
{
    if (blocks_.isEmpty()) return nullptr;
    const auto offset = number - block_number(blocks_.first().first);
    if (offset >= 0 && offset < blocks_.size() && block_number(blocks_.at(offset).first) == number)
        return &blocks_.at(offset);
    const auto it = std::lower_bound(blocks_.cbegin(), blocks_.cend(), number,
                                     [](const block& part, track_id key) { return block_number(part.first) < key; });
    return it != blocks_.cend() && block_number(it->first) == number ? &*it : nullptr;
}

QStringView track_search::text(track_id id) const
{
    const auto* part = find_block(block_number(id));
    if (!part) return {};
    const auto pos = id - part->first;
    if (pos < 0 || pos + 1 >= part->offsets.size()) return {};
    return QStringView(part->text).sliced(part->offsets.at(pos), part->offsets.at(pos + 1) - part->offsets.at(pos));
}

track_store::track_store()
{
    pool_.setMaxThreadCount(1);
    compact_.setSingleShot(true);
    QObject::connect(&compact_, &QTimer::timeout, &compact_, [this]
    {
        previous_ = snapshot();
        pending_ = {};
        prepare();
        compacted_.setFuture(QFuture<void>(pending_));
    });
    QObject::connect(&compacted_, &QFutureWatcherBase::finished, &compacted_, [this]
    {
        if (const auto current = snapshot())
            edits_.removeIf([&](auto it) { return current->text(it.key()) == it.value(); });
    });
}

void track_store::prepare_library(track_paths& paths)
{
    if (library_catalog::large() && QSqlDatabase::database().databaseName() != ":memory:") prepare();
    paths.reload(&pool_);
}

void track_store::prepare()
{
    if (pending_.isValid()) return;
    const auto file = QSqlDatabase::database().databaseName();
    pending_ = QtConcurrent::run(&pool_, [file, writer = &pool_, previous = std::move(previous_)] {
        const auto name = QUuid::createUuid().toString();
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(file);
        db.setConnectOptions("QSQLITE_OPEN_READONLY");
        auto index = db.open() ? track_search::read(db, writer, previous.get()) : nullptr;
        db = {};
        QSqlDatabase::removeDatabase(name);
        return index;
    });
}

void track_store::invalidate()
{
    compact_.stop();
    if (pending_.isValid() && !pending_.isFinished()) pending_.cancel();
    previous_ = snapshot();
    pending_ = {};
    clear_metadata();
    edits_.clear();
}

std::optional<track_id> track_store::id_for_path(const QString& path)
{
    if (const auto* cached = ids_.object(path)) return *cached;
    auto id = playlist_catalog::song_id(path);
    if (id) ids_.insert(path, new track_id(*id));
    return id;
}

void track_store::library_updated(const library_changes& changes)
{
    for (const auto& path : changes.removed)
    {
        if (const auto* id = ids_.object(path))
        {
            songs_.remove(*id);
            edits_.remove(*id);
            ids_.remove(path);
        }
    }
    if (changes.reset || !changes.renamed.isEmpty() || (pending_.isValid() && changes.added.size() > 64))
    {
        const bool active = pending_.isValid();
        invalidate();
        if (active) prepare();
        return;
    }
    for (auto it = changes.tags.cbegin(); it != changes.tags.cend(); ++it)
    {
        if (!it->id || (!pending_.isValid() && !songs_.contains(*it->id))) continue;
        const Song song{it.key(), QFileInfo(it.key()).fileName(), it->duration_ms, it->title, it->artist, it->album};
        if (pending_.isValid()) update(*it->id, song);
        else cache_song(*it->id, song);
    }
    if (!pending_.isValid()) return;
    for (int row = 0; row < changes.added.size(); ++row)
    {
        const auto* song = lookup(changes.added, row, {});
        if (!song)
        {
            invalidate();
            prepare();
            return;
        }
        edits_.insert(changes.added.at(row), song_search_text(*song));
    }
    if (!changes.added.isEmpty() && edits_.size() >= songs_.maxCost()) compact_.start(1000);
}

bool track_store::ready(QFutureWatcher<void>& watcher) const
{
    if (!pending_.isValid() || pending_.isFinished()) return true;
    watcher.setFuture(QFuture<void>(pending_));
    return false;
}

std::shared_ptr<const track_search> track_store::snapshot() const
{
    return pending_.resultCount() ? pending_.result() : nullptr;
}

std::shared_ptr<const track_search> track_store::search()
{
    auto index = snapshot();
    if (!index && pending_.isValid() && pending_.isFinished())
    {
        pending_ = {};
        prepare();
    }
    return index;
}

QStringView track_store::text(track_id id, const track_search* index) const
{
    if (!edits_.isEmpty())
    {
        auto it = edits_.constFind(id);
        if (it != edits_.cend()) return *it;
    }
    return index ? index->text(id) : QStringView{};
}

void track_store::update(track_id id, const Song& song)
{
    ids_.insert(song.file_path, new track_id(id));
    edits_.insert(id, song_search_text(song));
    if (edits_.size() >= songs_.maxCost()) compact_.start(1000);
    cache_song(id, song);
}

const Song* track_store::lookup(const QList<track_id>& order, int row, const QList<int>& hits)
{
    const auto id = order.at(row);
    if (auto* song = songs_.object(id)) return song;
    QStringList keys{QString::number(id)};
    if (hits.isEmpty())
    {
        for (qsizetype i = row + 1; i < order.size() && i - row < 24; ++i)
            if (!songs_.contains(order.at(i))) keys.append(QString::number(order.at(i)));
    }
    else
    {
        auto it = std::upper_bound(hits.cbegin(), hits.cend(), row);
        for (int i = 1; i < 24 && it != hits.cend(); ++i, ++it)
            if (!songs_.contains(order.at(*it))) keys.append(QString::number(order.at(*it)));
    }
    QSqlQuery q;
    q.setForwardOnly(true);
    if (!q.exec("SELECT song_id,file_path,file_name,duration_ms,title,artist,album FROM Songs WHERE song_id IN (" + keys.join(',') + ")"))
        return nullptr;
    while (q.next())
    {
        auto* song = new Song{q.value(1).toString(), q.value(2).toString(), qMax<qint64>(0, q.value(3).toLongLong()),
                              q.value(4).toString(), q.value(5).toString(), q.value(6).toString()};
        const auto fetched = q.value(0).toLongLong();
        ids_.insert(song->file_path, new track_id(fetched));
        songs_.insert(fetched, song);
    }
    return songs_.object(id);
}
