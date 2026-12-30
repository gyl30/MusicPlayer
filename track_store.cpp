#include "track_store.h"
#include "song_text.h"

#include <QFile>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>

namespace
{
QByteArray generation(QSqlDatabase db)
{
    QSqlQuery q(db);
    if (!q.exec("CREATE TABLE IF NOT EXISTS SearchGeneration (id INTEGER PRIMARY KEY, token BLOB NOT NULL)") ||
        !q.exec("CREATE TRIGGER IF NOT EXISTS SearchInsert AFTER INSERT ON Songs BEGIN DELETE FROM SearchGeneration; END") ||
        !q.exec("CREATE TRIGGER IF NOT EXISTS SearchDelete AFTER DELETE ON Songs BEGIN DELETE FROM SearchGeneration; END") ||
        !q.exec("CREATE TRIGGER IF NOT EXISTS SearchUpdate AFTER UPDATE OF song_id,file_path,file_name,title,artist,album "
                "ON Songs BEGIN DELETE FROM SearchGeneration; END")) return {};
    if (!q.exec("SELECT token FROM SearchGeneration WHERE id=1")) return {};
    if (q.next()) return q.value(0).toByteArray();
    if (!q.exec("INSERT OR IGNORE INTO SearchGeneration VALUES(1,randomblob(16))") ||
        !q.exec("SELECT token FROM SearchGeneration WHERE id=1") || !q.next()) return {};
    return q.value(0).toByteArray();
}

constexpr qint64 max_cache_bytes = 128 * 1024 * 1024;
}

quint64 track_search::checksum() const
{
    auto hash = qHashBits(ids_.constData(), ids_.size() * sizeof(track_id));
    hash = qHashBits(offsets_.constData(), offsets_.size() * sizeof(qsizetype), hash);
    return qHashBits(text_.constData(), text_.size() * sizeof(QChar), hash);
}

void track_search::save(const QString& file, const QByteArray& token) const
{
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly)) return;
    out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const quint64 header[] = {quint64(ids_.size()), checksum()};
    const auto write = [&out](const auto& values)
    {
        const qint64 bytes = values.size() * sizeof(*values.constData());
        return out.write(reinterpret_cast<const char*>(values.constData()), bytes) == bytes;
    };
    if (out.write(token) == token.size() && out.write(reinterpret_cast<const char*>(header), sizeof(header)) == sizeof(header)
        && write(ids_) && write(offsets_) && write(text_) && out.pos() <= max_cache_bytes) out.commit();
}

bool track_search::restore(const QString& file, const QByteArray& token)
{
    QFile in(file);
    quint64 header[2];
    if (!in.open(QIODevice::ReadOnly) || in.size() > max_cache_bytes || in.read(token.size()) != token ||
        in.read(reinterpret_cast<char*>(header), sizeof(header)) != sizeof(header)) return false;
    const auto bytes = in.size() - in.pos();
    if (header[0] > quint64(max_cache_bytes) / (sizeof(track_id) + sizeof(qsizetype))) return false;
    const qsizetype count = static_cast<qsizetype>(header[0]);
    const qint64 chars = bytes - qint64(count * sizeof(track_id) + (count + 1) * sizeof(qsizetype));
    if (chars < 0 || chars % sizeof(QChar)) return false;
    const auto read = [&in](auto& values, qsizetype count)
    {
        values.resize(count);
        const qint64 n = count * sizeof(*values.data());
        return in.read(reinterpret_cast<char*>(values.data()), n) == n;
    };
    return read(ids_, count) && read(offsets_, count + 1) && read(text_, chars / sizeof(QChar)) &&
           offsets_.first() == 0 && offsets_.last() == text_.size() &&
           std::is_sorted(offsets_.cbegin(), offsets_.cend()) && std::is_sorted(ids_.cbegin(), ids_.cend()) &&
           checksum() == header[1];
}

std::shared_ptr<const track_search> track_search::read(QSqlDatabase db, QThreadPool* writer)
{
    const auto token = writer ? generation(db) : QByteArray{};
    const auto file = db.databaseName() + ".search-v1";
    auto index = std::make_shared<track_search>();
    if (token.size() == 16 && index->restore(file, token)) return index;
    *index = {};
    QSqlQuery query(db);
    query.setForwardOnly(true);
    if (!query.exec(R"(
        SELECT song_id, file_name || char(10) || COALESCE(title,'') || char(10) ||
               COALESCE(artist,'') || char(10) || COALESCE(album,'')
        FROM Songs ORDER BY song_id
    )")) return {};
    while (query.next())
    {
        index->ids_.append(query.value(0).toLongLong());
        index->offsets_.append(index->text_.size());
        index->text_.append(normalize_display_text(query.value(1).toString()));
    }
    if (query.lastError().isValid()) return {};
    index->offsets_.append(index->text_.size());
    query.finish();
    if (token.size() == 16) writer->start([index, file, token] { index->save(file, token); });
    return index;
}

QStringView track_search::text(track_id id) const
{
    if (ids_.isEmpty()) return {};
    const auto offset = quint64(id) - quint64(ids_.first());
    qsizetype pos;
    if (offset < quint64(ids_.size()) && ids_.at(offset) == id) pos = offset;
    else
    {
        const auto it = std::lower_bound(ids_.cbegin(), ids_.cend(), id);
        if (it == ids_.cend() || *it != id) return {};
        pos = it - ids_.cbegin();
    }
    return QStringView(text_).sliced(offsets_.at(pos), offsets_.at(pos + 1) - offsets_.at(pos));
}

track_store::track_store() { pool_.setMaxThreadCount(1); }

void track_store::prepare()
{
    if (pending_.isStarted()) return;
    const auto file = QSqlDatabase::database().databaseName();
    pending_ = QtConcurrent::run(&pool_, [file, writer = &pool_] {
        const auto name = QUuid::createUuid().toString();
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(file);
        auto index = db.open() ? track_search::read(db, writer) : nullptr;
        db = {};
        QSqlDatabase::removeDatabase(name);
        return index;
    });
}

void track_store::invalidate()
{
    pool_.clear();
    pending_ = {};
    songs_.clear();
    edits_.clear();
}

bool track_store::ready(QFutureWatcher<void>& watcher) const
{
    if (!pending_.isStarted() || pending_.isFinished()) return true;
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
    if (index || !pending_.isStarted() || !pending_.isFinished()) return index;
    index = track_search::read(QSqlDatabase::database());
    pending_ = QtFuture::makeReadyFuture(index);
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
    edits_.insert(id, song_search_text(song));
    songs_.insert(id, new Song(song));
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
        songs_.insert(q.value(0).toLongLong(), song);
    }
    return songs_.object(id);
}
