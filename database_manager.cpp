#include <QStandardPaths>
#include <QDir>
#include <QSqlQuery>
#include <QSqlError>
#include <QVariant>
#include <QUuid>
#include <QFileInfo>
#include <QFile>
#include <algorithm>
#include <limits>
#include <QtGlobal>
#include <QSet>
#include "log.h"
#include "database_manager.h"
#include "folder_sync.h"
#include "library_maintenance.h"
#include "search_blocks.h"
#include "scoped_exit.h"

// 写入 PRAGMA user_version，标签识别规则变化需要重新扫描时递增。
constexpr int kTagTextVersion = 2;

// next() 返回 false 可能是读完，也可能是中途出错。
static bool read_completed(const QSqlQuery& query, const char* what)
{
    if (query.lastError().isValid())
    {
        LOG_ERROR("{}失败 {}", what, query.lastError().text().toStdString());
        return false;
    }
    return true;
}

static bool clear_removal(QSqlDatabase db)
{
    QSqlQuery query(db);
    return query.exec("DELETE FROM temp.RemovedLinks") &&
           query.exec("DELETE FROM temp.RemovedMeasurements") &&
           query.exec("DELETE FROM temp.RemovedSongs");
}

database_manager::database_manager(QObject* parent) : QObject(parent)
{
    undo_timer_.setSingleShot(true);
    undo_timer_.setTimerType(Qt::PreciseTimer);
    undo_timer_.setInterval(undo_seconds * 1000);
    connect(&undo_timer_, &QTimer::timeout, this, [this] { clear_removal(db_); });
}

database_manager::~database_manager()
{
    jobs_.drain();
    const QString connection_name = db_.connectionName();
    if (db_.isOpen())
    {
        db_.close();
    }
    db_ = QSqlDatabase();
    if (!connection_name.isEmpty())
    {
        QSqlDatabase::removeDatabase(connection_name);
    }
}

bool database_manager::open_database()
{
    const QString app_data_path = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir dir(app_data_path);
    if (!dir.exists())
    {
        dir.mkpath(".");
    }
    const QString db_path = app_data_path + "/music_library.db";

    db_ = QSqlDatabase::addDatabase("QSQLITE");
    db_.setDatabaseName(db_path);

    if (!db_.open())
    {
        LOG_ERROR("无法打开数据库 path {} error {}", db_path.toStdString(), db_.lastError().text().toStdString());
        return false;
    }

    LOG_INFO("数据库已成功打开于 {}", db_path.toStdString());
    return true;
}

static bool ensure_songs_duration_column()
{
    QSqlQuery query;
    if (!query.exec("PRAGMA table_info(Songs)"))
    {
        LOG_ERROR("读取 Songs 表结构失败 {}", query.lastError().text().toStdString());
        return false;
    }

    while (query.next())
    {
        if (query.value(1).toString() == QStringLiteral("duration_ms"))
        {
            return true;
        }
    }

    QSqlQuery alter_query;
    if (!alter_query.exec("ALTER TABLE Songs ADD COLUMN duration_ms INTEGER"))
    {
        LOG_ERROR("添加 Songs 表 duration_ms 列失败 {}", alter_query.lastError().text().toStdString());
        return false;
    }
    return true;
}

static bool create_tables()
{
    QSqlQuery query;

    if (!query.exec("PRAGMA foreign_keys = ON;"))
    {
        LOG_WARN("无法开启外键约束 {}", query.lastError().text().toStdString());
    }

    if (!query.exec(R"(
        CREATE TABLE IF NOT EXISTS Songs (
            song_id     INTEGER PRIMARY KEY AUTOINCREMENT,
            file_path   TEXT UNIQUE NOT NULL,
            file_name   TEXT NOT NULL,
            title       TEXT,
            artist      TEXT,
            album       TEXT,
            duration_ms INTEGER,
            play_count  INTEGER NOT NULL DEFAULT 0,
            rating      INTEGER CHECK(rating >= 1 AND rating <= 5),
            date_added  DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP
        )
    )"))
    {
        LOG_ERROR("创建 Songs 表失败 {}", query.lastError().text().toStdString());
        return false;
    }
    if (!query.exec(R"(
        CREATE TABLE IF NOT EXISTS Measurements (
            song_id INTEGER PRIMARY KEY REFERENCES Songs(song_id) ON DELETE CASCADE,
            bytes INTEGER NOT NULL, modified INTEGER NOT NULL, loudness REAL NOT NULL, peak REAL NOT NULL,
            span REAL NOT NULL, high REAL NOT NULL, bitrate INTEGER NOT NULL, errors INTEGER NOT NULL,
            digest BLOB NOT NULL, fp BLOB NOT NULL
        )
    )")) return false;
    if (!ensure_songs_duration_column())
    {
        return false;
    }

    if (!query.exec(R"(
        CREATE TABLE IF NOT EXISTS Playlists (
            playlist_id INTEGER PRIMARY KEY AUTOINCREMENT,
            name        TEXT NOT NULL
        )
    )"))
    {
        LOG_ERROR("创建 Playlists 表失败 {}", query.lastError().text().toStdString());
        return false;
    }

    if (!query.exec(R"(
        CREATE TABLE IF NOT EXISTS PlaylistSongs (
            playlist_id INTEGER,
            song_id     INTEGER,
            position    INTEGER NOT NULL,
            PRIMARY KEY (playlist_id, song_id),
            FOREIGN KEY (playlist_id) REFERENCES Playlists(playlist_id) ON DELETE CASCADE,
            FOREIGN KEY (song_id) REFERENCES Songs(song_id) ON DELETE CASCADE
        )
    )"))
    {
        LOG_ERROR("创建 PlaylistSongs 表失败 {}", query.lastError().text().toStdString());
        return false;
    }

    return query.exec("CREATE TABLE IF NOT EXISTS FolderState (id INTEGER PRIMARY KEY, snapshot BLOB NOT NULL)") &&
           query.exec("INSERT OR IGNORE INTO FolderState VALUES (1, X'7B7D')");
}

namespace
{
class write_transaction
{
   public:
    write_transaction(QSqlDatabase& db, const char* operation)
        : db_(db), operation_(operation), active_(db.transaction())
    {
        if (!active_) LOG_ERROR("{} 开启事务失败 {}", operation_, db_.lastError().text().toStdString());
    }
    Q_DISABLE_COPY(write_transaction)
    ~write_transaction() { if (active_) db_.rollback(); }

    bool active() const { return active_; }
    bool commit()
    {
        if (!active_) return false;
        if (!db_.commit())
        {
            LOG_ERROR("{} 提交事务失败 {}", operation_, db_.lastError().text().toStdString());
            return false;
        }
        active_ = false;
        return true;
    }

   private:
    QSqlDatabase& db_;
    const char* operation_;
    bool active_;
};
}

// 旧版本会把西文标签误转成汉字，把部分中文标签解成乱码或空白。清空可能受影响歌曲的标题即可重新扫描，
// 歌手和专辑留到扫描成功时才覆盖，文件暂时无法访问也不会丢失。
static void upgrade_song_tags(QSqlDatabase& db)
{
    QSqlQuery query(db);
    if (!query.exec("PRAGMA user_version") || !query.next())
    {
        LOG_WARN("读取数据库版本失败 {}", query.lastError().text().toStdString());
        return;
    }
    if (query.value(0).toInt() >= kTagTextVersion)
    {
        return;
    }
    query.finish();

    write_transaction transaction(db, __func__);
    if (!transaction.active()) return;
    if (!query.exec("UPDATE Songs SET title = NULL "
                    "WHERE title = '' OR title GLOB '*[^ -~]*' OR artist = '' OR artist GLOB '*[^ -~]*' "
                    "OR album = '' OR album GLOB '*[^ -~]*'"))
    {
        LOG_WARN("标记待重新扫描的歌曲失败 {}", query.lastError().text().toStdString());
        return;
    }
    const int affected = query.numRowsAffected();
    if (!query.exec(QString("PRAGMA user_version = %1").arg(kTagTextVersion)))
    {
        LOG_WARN("更新数据库版本失败 {}", query.lastError().text().toStdString());
        return;
    }
    if (!transaction.commit()) return;
    LOG_INFO("标签升级完成 待重新扫描 {} 首", affected);
}

static bool setup_search_generation(QSqlDatabase db)
{
    if (search_blocks::installed(db)) return true;
    write_transaction transaction(db, __func__);
    if (!transaction.active()) return false;
    QSqlQuery query(db);
    for (const auto* name : {"SearchInsert", "SearchDelete", "SearchUpdate", "SearchBlockInsert", "SearchBlockDelete", "SearchBlockUpdate"})
        if (!query.exec(QString("DROP TRIGGER IF EXISTS %1").arg(name))) return false;

    const auto exec = [&](const QString& sql) { return query.exec(sql.arg(search_blocks::shift)); };
    // 空块不计入搜索缓存上限。按主键范围判断，避免遍历其余歌曲。
    const auto prune = QStringLiteral("DELETE FROM SearchBlocks WHERE id=(OLD.song_id >> %1) "
                                      "AND NOT EXISTS (SELECT 1 FROM Songs WHERE song_id BETWEEN "
                                      "((OLD.song_id >> %1) << %1) AND (OLD.song_id | ((1 << %1)-1))); ");
    if (!query.exec("CREATE TABLE IF NOT EXISTS SearchBlocks (id INTEGER PRIMARY KEY, token BLOB NOT NULL)") ||
        !query.exec("DELETE FROM SearchBlocks") ||
        !exec("WITH RECURSIVE blocks(id) AS (SELECT min(song_id) >> %1 FROM Songs UNION ALL "
              "SELECT (SELECT song_id >> %1 FROM Songs WHERE song_id > ((id << %1) | ((1 << %1)-1)) "
              "ORDER BY song_id LIMIT 1) FROM blocks WHERE id IS NOT NULL) "
              "INSERT INTO SearchBlocks SELECT id,randomblob(16) FROM blocks WHERE id IS NOT NULL") ||
        !exec("CREATE TRIGGER SearchBlockInsert AFTER INSERT ON Songs BEGIN "
              "INSERT INTO SearchBlocks VALUES(NEW.song_id >> %1,randomblob(16)) "
              "ON CONFLICT(id) DO UPDATE SET token=excluded.token; END") ||
        !exec("CREATE TRIGGER SearchBlockDelete AFTER DELETE ON Songs BEGIN "
              "UPDATE SearchBlocks SET token=randomblob(16) WHERE id=OLD.song_id >> %1; " + prune + "END") ||
        !exec("CREATE TRIGGER SearchBlockUpdate AFTER UPDATE ON Songs "
              "WHEN OLD.song_id IS NOT NEW.song_id OR OLD.file_name IS NOT NEW.file_name OR OLD.title IS NOT NEW.title "
              "OR OLD.artist IS NOT NEW.artist OR OLD.album IS NOT NEW.album BEGIN "
              "UPDATE SearchBlocks SET token=randomblob(16) WHERE id=OLD.song_id >> %1 AND id != NEW.song_id >> %1; " + prune +
              "INSERT INTO SearchBlocks VALUES(NEW.song_id >> %1,randomblob(16)) "
              "ON CONFLICT(id) DO UPDATE SET token=excluded.token; END")) return false;
    if (!transaction.commit()) return false;
    QFile::remove(db.databaseName() + ".search-v1");
    return true;
}

bool database_manager::initialize()
{
    if (db_.isOpen()) return true;
    if (!open_database())
    {
        return false;
    }
    bool readable = create_tables();
    if (readable)
    {
        get_all_playlist_summaries(&readable);
    }
    if (!readable)
    {
        // 之后的读写一律失败，不再改动读不出来的数据库。
        db_.close();
        return false;
    }
    QSqlQuery index(db_);
    if (!index.exec("CREATE INDEX IF NOT EXISTS PlaylistOrder ON PlaylistSongs(playlist_id, position, song_id)"))
        LOG_WARN("创建歌单顺序索引失败 {}", index.lastError().text().toStdString());
    if (!index.exec("CREATE INDEX IF NOT EXISTS SongPlaylists ON PlaylistSongs(song_id, playlist_id)"))
        LOG_WARN("创建歌曲所属歌单索引失败 {}", index.lastError().text().toStdString());
    if (!index.exec("CREATE INDEX IF NOT EXISTS PendingScans ON Songs(song_id) WHERE duration_ms IS NULL OR title IS NULL"))
        LOG_WARN("创建待扫描歌曲索引失败 {}", index.lastError().text().toStdString());
    // 升级失败只影响标签显示，不阻止使用音乐库，下次启动时重试。
    upgrade_song_tags(db_);
    if (!setup_search_generation(db_)) LOG_WARN("无法初始化搜索缓存，按需读取曲目");
    jobs_.start(db_.connectionName(), [this](QSqlDatabase& db, const database_jobs::job& job) { run_job(db, job); });
    return true;
}

Playlist database_manager::create_playlist(const QString& name)
{
    const auto edit = jobs_.edit();
    Playlist new_playlist;
    new_playlist.name = name;

    QSqlQuery query;
    query.prepare("INSERT INTO Playlists (name) VALUES (:name)");
    query.bindValue(":name", name);

    if (!query.exec())
    {
        LOG_ERROR("创建播放列表 {} 失败 {}", name.toStdString(), query.lastError().text().toStdString());
        return new_playlist;
    }

    new_playlist.id = query.lastInsertId().toLongLong();
    return new_playlist;
}

bool database_manager::delete_playlist(qint64 playlist_id)
{
    const auto edit = jobs_.edit();
    QSqlQuery query;
    query.prepare("DELETE FROM Playlists WHERE playlist_id = :id");
    query.bindValue(":id", playlist_id);
    if (!query.exec())
    {
        LOG_ERROR("删除播放列表 ID {} 失败 {}", playlist_id, query.lastError().text().toStdString());
        return false;
    }
    return query.numRowsAffected() == 1;
}

bool database_manager::rename_playlist(qint64 playlist_id, const QString& new_name)
{
    const auto edit = jobs_.edit();
    QSqlQuery query;
    query.prepare("UPDATE Playlists SET name = :name WHERE playlist_id = :id");
    query.bindValue(":name", new_name);
    query.bindValue(":id", playlist_id);
    if (!query.exec())
    {
        LOG_ERROR("重命名播放列表 ID {} 失败 {}", playlist_id, query.lastError().text().toStdString());
        return false;
    }
    return query.numRowsAffected() == 1;
}

QList<Playlist> database_manager::get_all_playlist_summaries(bool* ok)
{
    (void)this;
    if (ok != nullptr) *ok = false;
    QList<Playlist> playlists;
    QSqlQuery query;
    if (!query.exec("SELECT playlist_id, name FROM Playlists ORDER BY playlist_id"))
    {
        LOG_ERROR("获取所有播放列表失败 {}", query.lastError().text().toStdString());
        return playlists;
    }

    while (query.next())
    {
        Playlist p;
        p.id = query.value("playlist_id").toLongLong();
        p.name = query.value("name").toString();
        playlists.append(p);
    }
    const bool completed = read_completed(query, "获取所有播放列表");
    if (ok != nullptr) *ok = completed;
    return playlists;
}

Playlist database_manager::get_playlist_with_songs(qint64 playlist_id)
{
    (void)this;
    Playlist playlist;
    QSqlQuery query_playlist;
    query_playlist.prepare("SELECT name FROM Playlists WHERE playlist_id = :id");
    query_playlist.bindValue(":id", playlist_id);

    if (!query_playlist.exec() || !query_playlist.next())
    {
        if (read_completed(query_playlist, "读取播放列表"))
        {
            LOG_WARN("找不到播放列表 ID {}", playlist_id);
        }
        return playlist;
    }
    playlist.name = query_playlist.value(0).toString();

    QSqlQuery query_songs;
    query_songs.setForwardOnly(true);
    const bool prepared = query_songs.prepare(R"(
        SELECT s.file_path, s.file_name, s.duration_ms, s.title, s.artist, s.album
        FROM PlaylistSongs ps
        JOIN Songs s ON ps.song_id = s.song_id
        WHERE ps.playlist_id = :id
        ORDER BY ps.position
    )");
    query_songs.bindValue(":id", playlist_id);

    if (prepared)
    {
        // prepare 失败后再执行会覆盖真正的错误原因。
        query_songs.exec();
    }
    // 同一歌单里歌手和专辑常有重复。限制临时索引的大小，读完后只保留共享的字符串。
    QSet<QString> tags;
    auto shared_tag = [&tags](const QString& value)
    {
        if (value.isEmpty()) return value;
        if (tags.size() >= 8192) tags.clear();
        return *tags.insert(value);
    };
    while (query_songs.next())
    {
        Song song;
        song.file_path = query_songs.value(0).toString();
        song.file_name = query_songs.value(1).toString();
        const QVariant duration_value = query_songs.value(2);
        song.duration_ms = duration_value.isNull() ? 0 : qMax<qint64>(0, duration_value.toLongLong());
        song.title = query_songs.value(3).toString();
        song.artist = shared_tag(query_songs.value(4).toString());
        song.album = shared_tag(query_songs.value(5).toString());
        playlist.songs.append(std::move(song));
    }
    if (!read_completed(query_songs, "读取播放列表歌曲"))
    {
        playlist.songs.clear();
        return playlist;
    }
    playlist.id = playlist_id;
    return playlist;
}

namespace
{
class song_queries
{
   public:
    explicit song_queries(const QSqlDatabase& db, QStringList* new_paths = nullptr)
        : lookup_(db), insert_(db), new_paths_(new_paths) {}

    qint64 get_or_create(const QString& file_path, QList<track_id>* created = nullptr)
    {
        if (lookup_.lastQuery().isEmpty() && !lookup_.prepare("SELECT song_id FROM Songs WHERE file_path=?"))
        {
            LOG_ERROR("准备查询歌曲条目失败 {}", lookup_.lastError().text().toStdString());
            return -1;
        }
        lookup_.bindValue(0, file_path);
        if (lookup_.exec() && lookup_.next())
        {
            const auto id = lookup_.value(0).toLongLong();
            lookup_.finish();
            return id;
        }
        if (!read_completed(lookup_, "查询歌曲条目")) return -1;

        if (insert_.lastQuery().isEmpty() && !insert_.prepare("INSERT INTO Songs (file_path, file_name) VALUES (?,?)"))
        {
            LOG_ERROR("准备创建歌曲条目失败 {}", insert_.lastError().text().toStdString());
            return -1;
        }
        insert_.bindValue(0, file_path);
        insert_.bindValue(1, QFileInfo(file_path).fileName());
        if (insert_.exec())
        {
            const auto id = insert_.lastInsertId().toLongLong();
            if (created) created->append(id);
            if (new_paths_) new_paths_->append(file_path);
            return id;
        }

        LOG_ERROR("创建歌曲条目 {} 失败 {}", file_path.toStdString(), insert_.lastError().text().toStdString());
        return -1;
    }

   private:
    QSqlQuery lookup_;
    QSqlQuery insert_;
    QStringList* new_paths_;
};
}

QList<LibrarySong> database_manager::get_library_songs(bool* ok)
{
    (void)this;
    if (ok != nullptr) *ok = false;
    QList<LibrarySong> songs;
    QSqlQuery query;
    query.setForwardOnly(true);
    if (!query.exec(R"(
        SELECT s.file_path, s.file_name, s.duration_ms, p.name, s.title, s.artist, s.album, s.song_id
        FROM Songs s
        LEFT JOIN PlaylistSongs ps ON ps.song_id = s.song_id
        LEFT JOIN Playlists p ON p.playlist_id = ps.playlist_id
        ORDER BY s.song_id, p.playlist_id
    )"))
    {
        LOG_ERROR("读取音乐库失败 {}", query.lastError().text().toStdString());
        return songs;
    }
    while (query.next())
    {
        const QString path = query.value(0).toString();
        if (songs.isEmpty() || songs.last().song.file_path != path)
        {
            LibrarySong entry;
            entry.id = query.value(7).toLongLong();
            entry.song.file_path = path;
            entry.song.file_name = query.value(1).toString();
            const QVariant duration_value = query.value(2);
            entry.song.duration_ms = duration_value.isNull() ? 0 : qMax<qint64>(0, duration_value.toLongLong());
            entry.song.title = query.value(4).toString();
            entry.song.artist = query.value(5).toString();
            entry.song.album = query.value(6).toString();
            songs.append(std::move(entry));
        }
        const auto playlist = query.value(3);
        if (!playlist.isNull())
        {
            songs.last().playlists.append(playlist.toString());
        }
    }
    const bool completed = read_completed(query, "读取音乐库");
    if (ok != nullptr) *ok = completed;
    return songs;
}

static bool begin_removal(QSqlDatabase db)
{
    QSqlQuery query(db);
    return query.exec("CREATE TEMP TABLE IF NOT EXISTS RemovedLinks AS SELECT * FROM PlaylistSongs WHERE 0") &&
           query.exec("CREATE TEMP TABLE IF NOT EXISTS RemovedSongs AS SELECT * FROM Songs WHERE 0") &&
           query.exec("CREATE UNIQUE INDEX IF NOT EXISTS temp.RemovedSongIds ON RemovedSongs(song_id)") &&
           query.exec("CREATE TEMP TABLE IF NOT EXISTS RemovedMeasurements AS SELECT * FROM Measurements WHERE 0") &&
           clear_removal(db);
}

static bool removed_playlists(QSqlDatabase db, QList<qint64>& ids)
{
    QSqlQuery query(db);
    if (!query.exec("SELECT DISTINCT playlist_id FROM temp.RemovedLinks ORDER BY playlist_id")) return false;
    while (query.next()) ids.append(query.value(0).toLongLong());
    return read_completed(query, "读取受影响歌单");
}

std::optional<int> database_manager::delete_songs(const QStringList& file_paths, QList<qint64>& affected_playlist_ids)
{
    affected_playlist_ids.clear();
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active() || !begin_removal(db_)) return std::nullopt;
    QSqlQuery query(db_);
    if (!query.prepare("INSERT OR IGNORE INTO temp.RemovedSongs SELECT * FROM Songs WHERE file_path=?")) return std::nullopt;
    for (const auto& path : file_paths)
    {
        query.bindValue(0, path);
        if (!query.exec()) return std::nullopt;
        if (query.numRowsAffected() == 0) continue;
        const auto plays = jobs_.pending_count(path);
        if (plays == 0) continue;
        QSqlQuery adjust(db_);
        if (!adjust.prepare("UPDATE temp.RemovedSongs SET play_count=play_count+? WHERE rowid=?")) return std::nullopt;
        adjust.addBindValue(plays);
        adjust.addBindValue(query.lastInsertId());
        if (!adjust.exec() || adjust.numRowsAffected() != 1) return std::nullopt;
    }
    QList<qint64> pending;
    if (!query.exec("INSERT INTO temp.RemovedLinks SELECT * FROM PlaylistSongs WHERE song_id IN (SELECT song_id FROM temp.RemovedSongs)") ||
        !query.exec("INSERT INTO temp.RemovedMeasurements SELECT * FROM Measurements WHERE song_id IN (SELECT song_id FROM temp.RemovedSongs)") ||
        !removed_playlists(db_, pending) ||
        !query.exec("DELETE FROM Songs WHERE song_id IN (SELECT song_id FROM temp.RemovedSongs)")) return std::nullopt;
    const int removed = query.numRowsAffected();
    if (removed == 0) return 0;
    if (!transaction.commit()) return std::nullopt;
    undo_timer_.start();
    jobs_.invalidate_scans(file_paths);
    jobs_.discard_counts(file_paths);
    emit scan_invalidated(file_paths);
    affected_playlist_ids.swap(pending);
    return removed;
}

bool database_manager::undo_removal(QList<qint64>& playlists, QList<track_id>& songs)
{
    playlists.clear();
    songs.clear();
    if (undo_timer_.remainingTime() <= 0) return true;
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active() || !removed_playlists(db_, playlists)) return false;
    QSqlQuery query(db_);
    if (!query.exec("SELECT song_id FROM temp.RemovedSongs ORDER BY song_id")) return false;
    while (query.next()) songs.append(query.value(0).toLongLong());
    if (!read_completed(query, "读取被移除歌曲")) return false;
    if (!query.exec("SELECT 1 FROM temp.RemovedLinks r JOIN PlaylistSongs p USING(playlist_id,position) LIMIT 1") ||
        query.next() || !read_completed(query, "检查歌单位置")) return false;
    if (!query.exec("INSERT INTO Songs SELECT * FROM temp.RemovedSongs") ||
        !query.exec("INSERT INTO Measurements SELECT * FROM temp.RemovedMeasurements") ||
        !query.exec("INSERT INTO PlaylistSongs SELECT * FROM temp.RemovedLinks") ||
        !clear_removal(db_) || !transaction.commit()) return false;
    undo_timer_.stop();
    return true;
}

static bool delete_links(QSqlDatabase db, qint64 playlist_id, const QList<track_id>& ids)
{
    QSqlQuery query(db);
    if (!query.prepare("DELETE FROM PlaylistSongs WHERE playlist_id=? AND song_id=?")) return false;
    query.bindValue(0, playlist_id);
    for (const auto id : ids)
    {
        query.bindValue(1, id);
        if (!query.exec() || query.numRowsAffected() != 1) return false;
    }
    return true;
}

bool database_manager::unlink_songs(qint64 playlist_id, const QList<qint64>& ids)
{
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active() || !begin_removal(db_)) return false;
    QSqlQuery query(db_);
    if (!query.prepare("INSERT INTO temp.RemovedLinks SELECT * FROM PlaylistSongs WHERE playlist_id=? AND song_id=?")) return false;
    query.bindValue(0, playlist_id);
    for (const auto id : ids)
    {
        query.bindValue(1, id);
        if (!query.exec()) return false;
    }
    if (!delete_links(db_, playlist_id, ids) || !transaction.commit()) return false;
    undo_timer_.start();
    return true;
}

static transfer_result place_tracks(QSqlDatabase db, const playlist_transfer& request, const QList<track_id>& selected,
                                    QMap<qint64, playlist_delta>& changes)
{
    if (selected.isEmpty()) return transfer_result::success;
    const bool reorder = request.source == request.target;
    QSqlQuery query(db);
    query.setForwardOnly(true);
    QList<track_id> order;
    QHash<track_id, qint64> previous;
    qint64 first = 0;
    const bool append = request.position < 0 && !reorder;
    if (append)
    {
        query.prepare("SELECT MAX(position) FROM PlaylistSongs WHERE playlist_id=?");
        query.addBindValue(request.target);
        if (!query.exec() || !query.next()) return transfer_result::read_failed;
        const auto last = query.value(0).isNull() ? -1 : query.value(0).toLongLong();
        if (last > std::numeric_limits<qint64>::max() - selected.size()) return transfer_result::write_failed;
        first = last + 1;
        order = selected;
    }
    else
    {
        query.prepare("SELECT song_id,position FROM PlaylistSongs WHERE playlist_id=? ORDER BY position,song_id");
        query.addBindValue(request.target);
        if (!query.exec()) return transfer_result::read_failed;
        const QSet<track_id> moved(selected.cbegin(), selected.cend());
        qsizetype insert_at = 0;
        while (query.next())
        {
            const auto id = query.value(0).toLongLong();
            const bool before = request.position < 0 || previous.size() < request.position;
            previous.insert(id, query.value(1).toLongLong());
            if (reorder && moved.contains(id)) continue;
            order.append(id);
            if (before) ++insert_at;
        }
        if (query.lastError().isValid()) return transfer_result::read_failed;
        auto tail = order.mid(insert_at);
        order.resize(insert_at);
        order.append(selected);
        order.append(tail);
    }
    query.finish();
    if (!query.prepare("INSERT INTO PlaylistSongs(playlist_id,song_id,position) VALUES(?,?,?) "
                       "ON CONFLICT(playlist_id,song_id) DO UPDATE SET position=excluded.position"))
        return transfer_result::write_failed;
    query.bindValue(0, request.target);
    for (qsizetype i = 0; i < order.size(); ++i)
    {
        const auto id = order.at(i);
        const auto old = previous.constFind(id);
        if (old != previous.cend() && *old == first + i) continue;
        query.bindValue(1, id);
        query.bindValue(2, first + i);
        if (!query.exec() || query.numRowsAffected() != 1) return transfer_result::write_failed;
        auto& delta = changes[request.target];
        if (append) delta.appended.append(id);
    }
    return transfer_result::success;
}

transfer_result database_manager::transfer_songs(const playlist_transfer& request, QMap<qint64, playlist_delta>& changes)
{
    const bool reorder = request.source == request.target;
    if (reorder && request.mode == song_transfer::copy) return transfer_result::success;
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active()) return transfer_result::write_failed;
    QSqlQuery query(db_);
    if (!query.prepare("SELECT s.song_id,src.position,dst.song_id,s.file_name,s.title,s.artist,s.album,s.duration_ms "
                       "FROM Songs s JOIN PlaylistSongs src ON src.song_id=s.song_id AND src.playlist_id=? "
                       "LEFT JOIN PlaylistSongs dst ON dst.song_id=s.song_id AND dst.playlist_id=? WHERE s.file_path=?"))
        return transfer_result::read_failed;
    query.bindValue(0, request.source);
    query.bindValue(1, request.target);
    QMap<std::pair<qint64, track_id>, bool> selection;
    for (const auto& path : request.paths)
    {
        query.bindValue(2, path);
        if (!query.exec()) return transfer_result::read_failed;
        if (query.next())
            selection.insert({query.value(1).toLongLong(), query.value(0).toLongLong()}, reorder || query.value(2).isNull());
        if (query.lastError().isValid()) return transfer_result::read_failed;
    }
    query.finish();
    QList<track_id> selected;
    QMap<qint64, playlist_delta> pending;
    for (auto it = selection.cbegin(); it != selection.cend(); ++it)
    {
        if (it.value()) selected.append(it.key().second);
        if (!reorder && request.mode == song_transfer::move) pending[request.source].removed.append(it.key().second);
    }
    const auto result = place_tracks(db_, request, selected, pending);
    if (result != transfer_result::success) return result;
    if (pending.contains(request.source) && !reorder && !delete_links(db_, request.source, pending[request.source].removed))
        return transfer_result::write_failed;
    if (!transaction.commit()) return transfer_result::write_failed;
    changes.swap(pending);
    return transfer_result::success;
}

static bool append_songs(QSqlDatabase& db, qint64 playlist_id, const QStringList& file_paths,
                         QList<track_id>* added = nullptr, QList<track_id>* created = nullptr, QStringList* new_paths = nullptr)
{
    QSqlQuery query_max_pos(db);
    query_max_pos.prepare("SELECT MAX(position) FROM PlaylistSongs WHERE playlist_id = :id");
    query_max_pos.bindValue(":id", playlist_id);

    if (!query_max_pos.exec() || !query_max_pos.next())
    {
        LOG_ERROR("读取歌曲位置失败 {}", query_max_pos.lastError().text().toStdString());
        return false;
    }
    qint64 current_max_pos = query_max_pos.value(0).isNull() ? -1 : query_max_pos.value(0).toLongLong();
    if (current_max_pos > std::numeric_limits<qint64>::max() - file_paths.size())
    {
        LOG_ERROR("播放列表 ID {} 的歌曲位置 {} 过大 无法继续添加", playlist_id, current_max_pos);
        return false;
    }

    QSqlQuery query_insert(db);
    query_insert.prepare("INSERT OR IGNORE INTO PlaylistSongs (playlist_id, song_id, position) VALUES (:pid, :sid, :pos)");

    song_queries songs(db, new_paths);
    for (const QString& path : file_paths)
    {
        qint64 song_id = songs.get_or_create(path, created);
        if (song_id == -1)
        {
            return false;
        }
        query_insert.bindValue(":pid", playlist_id);
        query_insert.bindValue(":sid", song_id);
        query_insert.bindValue(":pos", current_max_pos + 1);
        if (!query_insert.exec())
        {
            LOG_ERROR("添加歌曲 {} 到播放列表 ID {} 失败 {}", path.toStdString(), playlist_id, query_insert.lastError().text().toStdString());
            return false;
        }
        if (added && query_insert.numRowsAffected() == 1) added->append(song_id);
        current_max_pos += query_insert.numRowsAffected();
    }
    return true;
}

static bool add_songs(QSqlDatabase& db, std::optional<qint64> playlist, const QStringList& paths,
                      QList<track_id>* added, QList<track_id>* created, QStringList* new_paths = nullptr)
{
    write_transaction transaction(db, __func__);
    if (!transaction.active()) return false;
    QList<track_id> links, inserted;
    if (playlist)
    {
        if (!append_songs(db, *playlist, paths, &links, &inserted, new_paths)) return false;
    }
    else
    {
        song_queries songs(db, new_paths);
        for (const auto& path : paths)
            if (songs.get_or_create(path, &inserted) == -1) return false;
    }
    if (!transaction.commit()) return false;
    if (added) added->append(links);
    if (created) created->append(inserted);
    return true;
}

bool database_manager::add_songs_to_playlist(qint64 playlist_id, const QStringList& paths,
                                             QList<qint64>* added, QList<track_id>* created)
{
    const auto edit = jobs_.edit();
    QStringList new_paths;
    if (!add_songs(db_, playlist_id, paths, added, created, &new_paths)) return false;
    jobs_.discard_counts(new_paths);
    if (!new_paths.isEmpty()) emit scan_requested(new_paths);
    return true;
}

bool database_manager::add_songs_to_library(const QStringList& paths, QList<track_id>* created)
{
    const auto edit = jobs_.edit();
    QStringList new_paths;
    if (!add_songs(db_, std::nullopt, paths, nullptr, created, &new_paths)) return false;
    jobs_.discard_counts(new_paths);
    if (!new_paths.isEmpty()) emit scan_requested(new_paths);
    return true;
}

void database_manager::add_songs_async(std::optional<qint64> playlist, const QStringList& paths, add_callback done)
{
    if (!db_.isOpen())
    {
        QMetaObject::invokeMethod(this, [done] { done(false, {}, {}); }, Qt::QueuedConnection);
        return;
    }
    jobs_.enqueue([this, playlist, paths, done = std::move(done)](QSqlDatabase& db)
    {
        QList<track_id> added, created;
        const bool ok = db.isOpen() && add_songs(db, playlist, paths, &added, &created);
        QMetaObject::invokeMethod(this, [done, ok, added, created] { done(ok, added, created); }, Qt::QueuedConnection);
    });
}

bool database_manager::import_playlists(const QList<Playlist>& playlists, const QString& source_id)
{
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active()) return false;
    QSqlQuery query(db_);
    if (!query.exec("CREATE TABLE IF NOT EXISTS ImportedSources (source_id TEXT PRIMARY KEY)"))
    {
        LOG_ERROR("创建导入标记表失败 {}", query.lastError().text().toStdString());
        return false;
    }
    query.prepare("INSERT OR IGNORE INTO ImportedSources (source_id) VALUES (:id)");
    query.bindValue(":id", source_id);
    if (!query.exec())
    {
        LOG_ERROR("写入导入标记失败 {}", query.lastError().text().toStdString());
        return false;
    }
    if (query.numRowsAffected() == 0)
    {
        LOG_INFO("旧的播放列表文件此前已导入 不再重复导入");
        return true;
    }
    for (const auto& playlist : playlists)
    {
        const qint64 id = create_playlist(playlist.name).id;
        QStringList paths;
        for (const auto& song : playlist.songs) paths.append(song.file_path);
        if (id == -1 || !append_songs(db_, id, paths))
        {
            return false;
        }
    }
    return transaction.commit();
}

void database_manager::finish_import()
{
    const auto edit = jobs_.edit();
    QSqlQuery query(db_);
    if (!query.exec("DROP TABLE IF EXISTS ImportedSources"))
    {
        LOG_WARN("清除导入标记失败 {}", query.lastError().text().toStdString());
    }
}

bool database_manager::save_playlists(const QMap<qint64, Playlist>& playlists, QList<qint64>& changed_ids, QList<track_id>* created)
{
    changed_ids.clear();
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active()) return false;
    QList<track_id> inserted;
    song_queries songs(db_);
    QList<qint64> pending;
    for (auto it = playlists.constBegin(); it != playlists.constEnd(); ++it)
    {
        const qint64 playlist_id = it.key();
        if (it->id != playlist_id)
        {
            // 读取失败得到的空歌单不能用来覆盖原有歌曲。
            LOG_ERROR("拒绝保存未成功读取的播放列表 {}", playlist_id);
            return false;
        }
        QSqlQuery query(db_);
        query.prepare("SELECT playlist_id FROM Playlists WHERE playlist_id = :id");
        query.bindValue(":id", playlist_id);
        if (!query.exec() || !query.next())
        {
            LOG_ERROR("无法读取播放列表 {} {}", playlist_id, query.lastError().text().toStdString());
            return false;
        }

        struct SongLink
        {
            qint64 song_id;
            qint64 position;
        };
        QMap<QString, SongLink> existing;
        query.prepare("SELECT s.file_path, ps.song_id, ps.position FROM PlaylistSongs ps "
                      "JOIN Songs s ON s.song_id = ps.song_id WHERE ps.playlist_id = :id");
        query.bindValue(":id", playlist_id);
        if (!query.exec())
        {
            LOG_ERROR("读取播放列表歌曲失败 {}", query.lastError().text().toStdString());
            return false;
        }
        while (query.next())
        {
            existing.insert(query.value(0).toString(), {query.value(1).toLongLong(), query.value(2).toLongLong()});
        }
        if (!read_completed(query, "读取播放列表歌曲"))
        {
            return false;
        }

        QSet<QString> desired_paths;
        for (const auto& song : it->songs)
        {
            desired_paths.insert(song.file_path);
        }
        bool changed = false;
        for (auto link = existing.constBegin(); link != existing.constEnd(); ++link)
        {
            if (desired_paths.contains(link.key()))
            {
                continue;
            }
            query.prepare("DELETE FROM PlaylistSongs WHERE playlist_id = :pid AND song_id = :sid");
            query.bindValue(":pid", playlist_id);
            query.bindValue(":sid", link->song_id);
            if (!query.exec())
            {
                LOG_ERROR("移除播放列表歌曲失败 {}", query.lastError().text().toStdString());
                return false;
            }
            changed = true;
        }

        for (int position = 0; position < it->songs.size(); ++position)
        {
            const QString& path = it->songs[position].file_path;
            const auto link = existing.constFind(path);
            if (link != existing.constEnd() && link->position == position)
            {
                continue;
            }
            const qint64 song_id = link != existing.constEnd() ? link->song_id : songs.get_or_create(path, &inserted);
            if (song_id == -1)
            {
                return false;
            }
            if (link == existing.constEnd())
            {
                query.prepare("INSERT INTO PlaylistSongs (playlist_id, song_id, position) VALUES (:pid, :sid, :pos)");
            }
            else
            {
                query.prepare("UPDATE PlaylistSongs SET position = :pos WHERE playlist_id = :pid AND song_id = :sid");
            }
            query.bindValue(":pid", playlist_id);
            query.bindValue(":sid", song_id);
            query.bindValue(":pos", position);
            if (!query.exec())
            {
                LOG_ERROR("保存播放列表歌曲失败 {}", query.lastError().text().toStdString());
                return false;
            }
            changed = true;
        }
        if (changed)
        {
            pending.append(playlist_id);
        }
    }
    if (!transaction.commit()) return false;
    if (created) created->swap(inserted);
    changed_ids.swap(pending);
    return true;
}

static QStringList pending_scan_paths(QSqlDatabase& db)
{
    QSqlQuery query(db);
    query.setForwardOnly(true);
    // 标签缺失时保存为空字符串，NULL 表示还没扫描过，包括升级前已有时长的歌曲。
    if (!query.exec("SELECT file_path FROM Songs WHERE duration_ms IS NULL OR title IS NULL"))
    {
        LOG_ERROR("读取待扫描歌曲失败 {}", query.lastError().text().toStdString());
        return {};
    }
    QStringList paths;
    while (query.next())
    {
        paths.append(query.value(0).toString());
    }
    if (!read_completed(query, "读取待扫描歌曲")) return {};
    return paths;
}

void database_manager::request_scan()
{
    if (db_.isOpen()) jobs_.enqueue(database_jobs::scan_request{});
}

static bool apply_maintenance(QSqlDatabase& db, maintenance_action action, QList<maintenance_song>& songs)
{
    // 确认框打开到写入队列执行之间，文件或歌单关联可能已经改变。
    songs.removeIf([action](const auto& song) { return QFileInfo(song.path).isFile() != (action == maintenance_action::rescan); });
    if (songs.isEmpty()) return true;
    write_transaction transaction(db, __func__);
    if (!transaction.active()) return false;
    QSqlQuery memberships(db);
    if (action != maintenance_action::rescan &&
        !memberships.prepare("SELECT p.playlist_id FROM Songs s LEFT JOIN PlaylistSongs p ON p.song_id=s.song_id "
                             "WHERE s.song_id=? AND s.file_path=? ORDER BY p.playlist_id")) return false;
    QSqlQuery edit(db);
    switch (action)
    {
        case maintenance_action::clean_library:
            if (!edit.prepare("DELETE FROM Songs WHERE song_id=? AND file_path=?")) return false;
            break;
        case maintenance_action::clean_playlists:
            if (!edit.prepare("DELETE FROM PlaylistSongs WHERE song_id=?")) return false;
            break;
        case maintenance_action::rescan:
            if (!edit.prepare("UPDATE Songs SET duration_ms=NULL,title=NULL WHERE song_id=? AND file_path=?")) return false;
            break;
    }
    QList<maintenance_song> changed;
    for (const auto& song : std::as_const(songs))
    {
        if (action != maintenance_action::rescan)
        {
            memberships.bindValue(0, song.id);
            memberships.bindValue(1, song.path);
            if (!memberships.exec()) return false;
            QList<qint64> lists;
            bool found = false;
            while (memberships.next())
            {
                found = true;
                if (!memberships.isNull(0)) lists.append(memberships.value(0).toLongLong());
            }
            if (!read_completed(memberships, "复核失效歌曲")) return false;
            if (!found || song.playlists != lists) continue;
        }
        edit.bindValue(0, song.id);
        if (action != maintenance_action::clean_playlists) edit.bindValue(1, song.path);
        if (!edit.exec()) return false;
        if (edit.numRowsAffected()) changed.append(song);
    }
    songs.swap(changed);
    return transaction.commit();
}

void database_manager::maintain(maintenance_action action, const QList<maintenance_song>& songs, const QStringList& paths,
                                maintenance_callback done)
{
    if (action == maintenance_action::rescan)
    {
        const auto edit = jobs_.edit();
        jobs_.invalidate_scans(paths);
        emit scan_invalidated(paths);
    }
    jobs_.enqueue([this, action, batch = songs, done = std::move(done)](QSqlDatabase& db) mutable
    {
        const bool ok = db.isOpen() && apply_maintenance(db, action, batch);
        QMetaObject::invokeMethod(this, [ok, batch = std::move(batch), done = std::move(done)] { done(ok, batch); },
                                  Qt::QueuedConnection);
    });
}

bool database_manager::reset_scan_results(const QStringList& file_paths)
{
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active()) return false;
    QSqlQuery query(db_);
    query.prepare("UPDATE Songs SET duration_ms = NULL, title = NULL WHERE file_path = :path");
    for (const QString& path : file_paths)
    {
        query.bindValue(":path", path);
        if (!query.exec())
        {
            LOG_ERROR("标记重新扫描失败 file {} error {}", path.toStdString(), query.lastError().text().toStdString());
            return false;
        }
    }
    if (!transaction.commit()) return false;
    jobs_.invalidate_scans(file_paths);
    emit scan_invalidated(file_paths);
    return true;
}

static bool update_scan_results(QSqlDatabase& db, const QMap<QString, scanned_song>& results, QMap<QString, scanned_song>& updated)
{
    write_transaction transaction(db, __func__);
    if (!transaction.active()) return false;
    QMap<QString, scanned_song> pending;
    QSqlQuery duration(db);
    if (!duration.prepare("SELECT duration_ms,song_id FROM Songs WHERE file_path = ?")) return false;
    QSqlQuery query(db);
    // 已从音乐库删除或已完成扫描的记录，不再接受排队中的旧结果。
    query.prepare("UPDATE Songs SET duration_ms = COALESCE(duration_ms, :duration), "
                  "title = :title, artist = :artist, album = :album "
                  "WHERE file_path = :path AND (duration_ms IS NULL OR title IS NULL)");
    for (auto it = results.constBegin(); it != results.constEnd(); ++it)
    {
        if (it.value().duration_ms == kSongScanFailed)
        {
            // 打开失败保持未扫描，文件恢复后下次入队重新扫描。
            continue;
        }
        query.bindValue(":path", it.key());
        query.bindValue(":duration", it.value().duration_ms);
        // 空字符串而不是 NULL，标记为已扫描。
        query.bindValue(":title", it.value().title.isNull() ? QString("") : it.value().title);
        query.bindValue(":artist", it.value().artist.isNull() ? QString("") : it.value().artist);
        query.bindValue(":album", it.value().album.isNull() ? QString("") : it.value().album);
        if (!query.exec())
        {
            LOG_ERROR("更新扫描结果失败 file {} error {}", it.key().toStdString(), query.lastError().text().toStdString());
            return false;
        }
        if (query.numRowsAffected() > 0)
        {
            duration.bindValue(0, it.key());
            if (!duration.exec() || !duration.next())
            {
                LOG_ERROR("读取已保存的时长失败 {}", duration.lastError().text().toStdString());
                return false;
            }
            auto saved = it.value();
            saved.duration_ms = duration.value(0).toLongLong();
            saved.id = duration.value(1).toLongLong();
            duration.finish();
            pending.insert(it.key(), saved);
        }
    }
    if (!transaction.commit()) return false;
    updated.swap(pending);
    return true;
}

void database_manager::save_scan_results(const QStringList& paths, const QMap<QString, scanned_song>& results)
{
    if (db_.isOpen()) jobs_.enqueue(database_jobs::scan_batch{paths, results});
    else emit scan_finished(paths, {});
}

static void count_plays(QSqlDatabase& db, const database_jobs::play_counts& counts)
{
    if (counts.isEmpty()) return;
    write_transaction transaction(db, __func__);
    if (!transaction.active()) return;
    QSqlQuery query(db);
    query.prepare("UPDATE Songs SET play_count = play_count + ? WHERE file_path = ?");
    for (auto it = counts.cbegin(); it != counts.cend(); ++it)
    {
        query.bindValue(0, it.value());
        query.bindValue(1, it.key());
        if (!query.exec())
            LOG_WARN("更新播放次数失败 {} {}", it.key().toStdString(), query.lastError().text().toStdString());
    }
    transaction.commit();
}

void database_manager::run_job(QSqlDatabase& db, const database_jobs::job& job)
{
    if (const auto* scan = std::get_if<database_jobs::scan_batch>(&job))
    {
        QMap<QString, scanned_song> updated;
        if (db.isOpen()) update_scan_results(db, scan->results, updated);
        emit scan_finished(scan->paths, updated);
    }
    else if (const auto* counts = std::get_if<database_jobs::play_counts>(&job))
    {
        if (db.isOpen()) count_plays(db, *counts);
    }
    else if (const auto* write = std::get_if<database_jobs::write_job>(&job))
    {
        (*write)(db);
    }
    else if (db.isOpen()) emit scan_requested(pending_scan_paths(db));
}

void database_manager::increment_play_count(const QString& file_path)
{
    const auto edit = jobs_.edit();
    count_plays(db_, {{file_path, 1}});
}

void database_manager::queue_play_count(const QString& file_path)
{
    if (db_.isOpen()) jobs_.count(file_path);
}

std::optional<QList<measured_track>> database_manager::load_measurements(
    const QString& path, bool review, const std::function<bool()>& cancelled)
{
    const auto name = QUuid::createUuid().toString();
    DEFER(QSqlDatabase::removeDatabase(name));
    auto db = QSqlDatabase::addDatabase("QSQLITE", name);
    db.setDatabaseName(path);
    db.setConnectOptions("QSQLITE_OPEN_READONLY");
    if (!db.open()) return {};
    QSqlQuery query(db);
    query.setForwardOnly(true);
    const auto columns = review ? QStringLiteral(", span, high, bitrate, errors, digest, fp") : QString{};
    if (!query.exec("SELECT s.song_id,file_path,album,duration_ms,bytes,modified,loudness,peak" + columns +
                    " FROM Songs s LEFT JOIN Measurements m ON m.song_id=s.song_id "
                    "AND length(fp)<=4194304 AND length(digest)=64 ORDER BY s.song_id")) return {};
    QList<measured_track> rows;
    while (query.next())
    {
        if (cancelled()) return {};
        auto& row = rows.emplaceBack();
        row.id = query.value(0).toLongLong();
        row.path = query.value(1).toString();
        row.album = query.value(2).toString();
        row.duration_ms = query.value(3).toLongLong();
        auto& info = row.info;
        info.bytes = query.isNull(4) ? -1 : query.value(4).toLongLong();
        info.modified = query.value(5).toLongLong();
        info.loudness = query.value(6).toDouble();
        info.peak = query.value(7).toDouble();
        if (review)
        {
            info.range = query.value(8).toDouble();
            info.high = query.value(9).toDouble();
            info.bitrate = query.value(10).toInt();
            info.errors = query.value(11).toBool();
            info.hash = query.value(12).toByteArray();
            info.fingerprint = query.value(13).toByteArray();
        }
    }
    if (!read_completed(query, "读取录音测量结果")) return {};
    return rows;
}

static bool write_measurements(QSqlDatabase& db, QList<measured_track>& batch)
{
    batch.removeIf([](const measured_track& track) { return !track.info.current(track.path); });
    if (batch.isEmpty()) return true;
    write_transaction transaction(db, __func__);
    if (!transaction.active()) return false;
    QSqlQuery q(db);
    if (!q.prepare("INSERT OR REPLACE INTO Measurements SELECT song_id,?,?,?,?,?,?,?,?,?,? "
                   "FROM Songs WHERE song_id=? AND file_path=?")) return false;
    for (auto& track : batch)
    {
        const auto& m = track.info;
        q.bindValue(0, m.bytes);
        q.bindValue(1, m.modified);
        q.bindValue(2, m.loudness);
        q.bindValue(3, m.peak);
        q.bindValue(4, m.range);
        q.bindValue(5, m.high);
        q.bindValue(6, m.bitrate);
        q.bindValue(7, m.errors);
        q.bindValue(8, m.hash);
        q.bindValue(9, m.fingerprint.isNull() ? QByteArray("") : m.fingerprint);
        q.bindValue(10, track.id);
        q.bindValue(11, track.path);
        if (!q.exec()) return false;
        if (!q.numRowsAffected()) track.path.clear();
    }
    batch.removeIf([](const measured_track& track) { return track.path.isEmpty(); });
    return transaction.commit();
}

void database_manager::store_measurements(QList<measured_track> batch, std::function<void(QList<measured_track>)> done)
{
    jobs_.enqueue([this, batch = std::move(batch), done = std::move(done)](QSqlDatabase& db) mutable
    {
        if (!db.isOpen() || !write_measurements(db, batch)) batch.clear();
        QMetaObject::invokeMethod(this, [done = std::move(done), batch = std::move(batch)]() mutable
        {
            done(std::move(batch));
        }, Qt::QueuedConnection);
    });
}

bool database_manager::merge_recordings(const QString& keep, const QString& remove, QList<qint64>& affected)
{
    if (keep == remove) return false;
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active()) return false;
    QSqlQuery q(db_);
    auto lookup = [&](const QString& path) -> qint64
    {
        q.prepare("SELECT song_id FROM Songs WHERE file_path=?");
        q.addBindValue(path);
        return q.exec() && q.next() ? q.value(0).toLongLong() : -1;
    };
    const qint64 target = lookup(keep), source = lookup(remove);
    if (target < 0 || source < 0) return false;
    q.prepare("SELECT playlist_id FROM PlaylistSongs WHERE song_id=?");
    q.addBindValue(source);
    if (!q.exec()) return false;
    while (q.next()) affected << q.value(0).toLongLong();
    if (!read_completed(q, "受影响的歌单")) return false;

    // 两个版本都在歌单里时，保留较早的位置。
    q.prepare("INSERT INTO PlaylistSongs(playlist_id,song_id,position) "
              "SELECT playlist_id,?,position FROM PlaylistSongs WHERE song_id=? "
              "ON CONFLICT(playlist_id,song_id) DO UPDATE SET position=min(PlaylistSongs.position,excluded.position)");
    q.addBindValue(target);
    q.addBindValue(source);
    if (!q.exec()) return false;
    q.prepare("UPDATE Songs SET play_count=play_count+?+(SELECT play_count FROM Songs WHERE song_id=?),"
              "rating=coalesce(rating,(SELECT rating FROM Songs WHERE song_id=?)) WHERE song_id=?");
    q.addBindValue(jobs_.pending_count(keep) + jobs_.pending_count(remove));
    q.addBindValue(source);
    q.addBindValue(source);
    q.addBindValue(target);
    if (!q.exec()) return false;
    q.prepare("DELETE FROM Songs WHERE song_id=?");
    q.addBindValue(source);
    if (!q.exec() || q.numRowsAffected() != 1 || !transaction.commit()) return false;
    jobs_.invalidate_scans({remove});
    jobs_.discard_counts({remove, keep});
    emit scan_invalidated({remove});
    return true;
}

static bool read_folder_inputs(QSqlDatabase& db, QList<folder_track>& paths, QByteArray& snapshot, const QSet<QString>& dirs)
{
    if (!db.open() || !db.transaction()) return false;
    QSqlQuery query(db);
    query.setForwardOnly(true);
    if (!query.exec("SELECT snapshot FROM FolderState WHERE id=1") || !query.next()) return false;
    snapshot = query.value(0).toByteArray();
    paths.clear();
    const auto read = [&]
    {
        if (!query.exec()) return false;
        while (query.next()) paths.append({query.value(0).toString(), query.value(1).toLongLong()});
        return read_completed(query, "读取同步路径");
    };
    if (dirs.isEmpty())
    {
        if (!query.prepare("SELECT file_path,song_id FROM Songs") || !read()) return false;
    }
    else
    {
        if (!query.prepare("SELECT file_path,song_id FROM Songs WHERE file_path>=? AND file_path<? "
                           "AND instr(substr(file_path,length(?)+1),'/')=0")) return false;
        for (const auto& dir : dirs)
        {
            const auto prefix = dir.endsWith('/') ? dir : dir + '/';
            query.bindValue(0, prefix);
            query.bindValue(1, prefix.chopped(1) + '0');
            query.bindValue(2, prefix);
            if (!read()) return false;
        }
    }
    return db.commit();
}

bool database_manager::folder_inputs(const QString& file, QList<folder_track>& paths, QByteArray& snapshot, const QSet<QString>& dirs)
{
    const auto name = QUuid::createUuid().toString();
    bool ok;
    {
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(file);
        db.setConnectOptions("QSQLITE_OPEN_READONLY");
        ok = read_folder_inputs(db, paths, snapshot, dirs);
    }
    QSqlDatabase::removeDatabase(name);
    return ok;
}

bool database_manager::apply_folders(const folder_changes& changes, const QByteArray& before, const QByteArray& after, QList<track_id>* created)
{
    const auto edit = jobs_.edit();
    write_transaction transaction(db_, __func__);
    if (!transaction.active()) return false;
    QSqlQuery query(db_);
    query.prepare("UPDATE FolderState SET snapshot=? WHERE id=1 AND snapshot=?");
    query.addBindValue(after);
    query.addBindValue(before);
    if (!query.exec() || query.numRowsAffected() != 1) return false;

    // 直接更新路径，保留歌曲 ID、歌单顺序、评分和播放次数。
    query.prepare("UPDATE Songs SET file_path=?, file_name=?, duration_ms=NULL, play_count=play_count+? WHERE file_path=? AND song_id=?");
    for (auto it = changes.renamed.cbegin(); it != changes.renamed.cend(); ++it)
    {
        if (!changes.confirmed_missing(it.key()) || !QFileInfo(it.value()).isFile()) return false;
        query.bindValue(0, it.value());
        query.bindValue(1, QFileInfo(it.value()).fileName());
        query.bindValue(2, jobs_.pending_count(it.key()));
        query.bindValue(3, it.key());
        query.bindValue(4, changes.original_ids.value(it.key()));
        if (!query.exec() || query.numRowsAffected() != 1) return false;
    }
    query.prepare("DELETE FROM Songs WHERE file_path=? AND song_id=?");
    for (const auto& path : changes.removed)
    {
        if (!changes.confirmed_missing(path)) return false;
        query.bindValue(0, path);
        query.bindValue(1, changes.original_ids.value(path));
        if (!query.exec() || query.numRowsAffected() != 1) return false;
    }
    QList<track_id> inserted;
    song_queries songs(db_);
    for (const auto& path : changes.added)
        if (!QFileInfo(path).isFile() || songs.get_or_create(path, &inserted) < 0) return false;

    for (const auto& path : changes.modified)
    {
        query.prepare("UPDATE Songs SET duration_ms=NULL WHERE file_path=?");
        query.addBindValue(path);
        if (!query.exec()) return false;
        query.prepare("DELETE FROM Measurements WHERE song_id=(SELECT song_id FROM Songs WHERE file_path=?)");
        query.addBindValue(path);
        if (!query.exec()) return false;
    }
    if (!transaction.commit()) return false;
    if (created) created->swap(inserted);
    const auto old_paths = changes.renamed.keys() + changes.removed;
    const auto invalidated = old_paths + changes.modified;
    jobs_.discard_counts(old_paths);
    jobs_.invalidate_scans(invalidated);
    emit scan_invalidated(invalidated);
    return true;
}
