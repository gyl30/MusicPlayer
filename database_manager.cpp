#include <QStandardPaths>
#include <QDir>
#include <QSqlQuery>
#include <QSqlError>
#include <QVariant>
#include <QFileInfo>
#include <algorithm>
#include <limits>
#include <QtGlobal>
#include <QSet>
#include "scoped_exit.h"
#include "log.h"
#include "database_manager.h"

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

database_manager::database_manager(QObject* parent) : QObject(parent) {}

database_manager::~database_manager()
{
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

    return true;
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

    if (!db.transaction())
    {
        LOG_WARN("开启标签升级事务失败 {}", db.lastError().text().toStdString());
        return;
    }
    auto rollback = make_scoped_exit([&] { db.rollback(); });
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
    if (!db.commit())
    {
        LOG_WARN("提交标签升级失败 {}", db.lastError().text().toStdString());
        return;
    }
    rollback.cancel();
    LOG_INFO("标签升级完成 待重新扫描 {} 首", affected);
}

bool database_manager::initialize()
{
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
    // 升级失败只影响标签显示，不阻止使用音乐库，下次启动时重试。
    upgrade_song_tags(db_);
    return true;
}

Playlist database_manager::create_playlist(const QString& name)
{
    (void)this;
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
    (void)this;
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
    (void)this;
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
    const bool prepared = query_songs.prepare(R"(
        SELECT s.song_id, s.file_path, s.file_name, s.duration_ms, s.title, s.artist, s.album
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
    while (query_songs.next())
    {
        Song song;
        song.file_path = query_songs.value(1).toString();
        song.file_name = query_songs.value(2).toString();
        const QVariant duration_value = query_songs.value(3);
        song.duration_ms = duration_value.isNull() ? 0 : qMax<qint64>(0, duration_value.toLongLong());
        song.title = query_songs.value(4).toString();
        song.artist = query_songs.value(5).toString();
        song.album = query_songs.value(6).toString();
        playlist.songs.append(song);
    }
    if (!read_completed(query_songs, "读取播放列表歌曲"))
    {
        playlist.songs.clear();
        return playlist;
    }
    playlist.id = playlist_id;
    return playlist;
}

qint64 database_manager::get_or_create_song_id(const QString& file_path)
{
    (void)this;
    QSqlQuery query;
    query.prepare("SELECT song_id FROM Songs WHERE file_path = :path");
    query.bindValue(":path", file_path);

    if (query.exec() && query.next())
    {
        return query.value(0).toLongLong();
    }
    if (!read_completed(query, "查询歌曲条目"))
    {
        return -1;
    }

    QFileInfo file_info(file_path);
    query.prepare("INSERT INTO Songs (file_path, file_name) VALUES (:path, :name)");
    query.bindValue(":path", file_path);
    query.bindValue(":name", file_info.fileName());

    if (query.exec())
    {
        return query.lastInsertId().toLongLong();
    }
    LOG_ERROR("创建歌曲条目 {} 失败 {}", file_path.toStdString(), query.lastError().text().toStdString());
    return -1;
}

QList<LibrarySong> database_manager::get_library_songs(bool* ok)
{
    (void)this;
    if (ok != nullptr) *ok = false;
    QList<LibrarySong> songs;
    QSqlQuery query;
    if (!query.exec(R"(
        SELECT s.file_path, s.file_name, s.duration_ms, p.name, s.title, s.artist, s.album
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
            entry.song.file_path = path;
            entry.song.file_name = query.value(1).toString();
            const QVariant duration_value = query.value(2);
            entry.song.duration_ms = duration_value.isNull() ? 0 : qMax<qint64>(0, duration_value.toLongLong());
            entry.song.title = query.value(4).toString();
            entry.song.artist = query.value(5).toString();
            entry.song.album = query.value(6).toString();
            songs.append(entry);
        }
        if (!query.value(3).isNull())
        {
            songs.last().playlists.append(query.value(3).toString());
        }
    }
    const bool completed = read_completed(query, "读取音乐库");
    if (ok != nullptr) *ok = completed;
    return songs;
}

bool database_manager::add_songs_to_library(const QStringList& file_paths)
{
    if (!db_.transaction())
    {
        LOG_ERROR("开启数据库事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    auto rollback = make_scoped_exit([&] { db_.rollback(); });
    for (const QString& path : file_paths)
    {
        if (get_or_create_song_id(path) == -1)
        {
            return false;
        }
    }
    if (!db_.commit())
    {
        LOG_ERROR("提交数据库事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    rollback.cancel();
    return true;
}

bool database_manager::delete_songs(const QStringList& file_paths, QList<qint64>& affected_playlist_ids)
{
    affected_playlist_ids.clear();
    if (!db_.transaction())
    {
        LOG_ERROR("开启数据库事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    auto rollback = make_scoped_exit([&]
    {
        db_.rollback();
        affected_playlist_ids.clear();
    });
    QSqlQuery query_playlists;
    query_playlists.prepare(R"(
        SELECT DISTINCT ps.playlist_id
        FROM PlaylistSongs ps
        JOIN Songs s ON s.song_id = ps.song_id
        WHERE s.file_path = :path
    )");
    QSqlQuery query_delete;
    query_delete.prepare("DELETE FROM Songs WHERE file_path = :path");
    for (const QString& path : file_paths)
    {
        query_playlists.bindValue(":path", path);
        if (!query_playlists.exec())
        {
            LOG_ERROR("查询歌曲 {} 所在歌单失败 {}", path.toStdString(), query_playlists.lastError().text().toStdString());
            return false;
        }
        while (query_playlists.next())
        {
            const qint64 id = query_playlists.value(0).toLongLong();
            if (!affected_playlist_ids.contains(id)) affected_playlist_ids.append(id);
        }
        if (!read_completed(query_playlists, "查询歌曲所在歌单"))
        {
            return false;
        }
        query_delete.bindValue(":path", path);
        if (!query_delete.exec())
        {
            LOG_ERROR("删除歌曲 {} 失败 {}", path.toStdString(), query_delete.lastError().text().toStdString());
            return false;
        }
    }
    if (!db_.commit())
    {
        LOG_ERROR("提交数据库事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    rollback.cancel();
    std::sort(affected_playlist_ids.begin(), affected_playlist_ids.end());
    return true;
}

bool database_manager::add_songs_to_playlist(qint64 playlist_id, const QStringList& file_paths)
{
    if (!db_.transaction())
    {
        LOG_ERROR("开启数据库事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    auto rollback = make_scoped_exit([&] { db_.rollback(); });
    if (!append_songs(playlist_id, file_paths))
    {
        return false;
    }
    if (!db_.commit())
    {
        LOG_ERROR("提交数据库事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    rollback.cancel();
    return true;
}

bool database_manager::append_songs(qint64 playlist_id, const QStringList& file_paths)
{
    QSqlQuery query_max_pos;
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

    QSqlQuery query_insert;
    query_insert.prepare("INSERT OR IGNORE INTO PlaylistSongs (playlist_id, song_id, position) VALUES (:pid, :sid, :pos)");

    for (const QString& path : file_paths)
    {
        qint64 song_id = get_or_create_song_id(path);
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
        current_max_pos += query_insert.numRowsAffected();
    }
    return true;
}

bool database_manager::import_playlists(const QList<Playlist>& playlists, const QString& source_id)
{
    if (!db_.transaction())
    {
        LOG_ERROR("开启导入事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    auto rollback = make_scoped_exit([&] { db_.rollback(); });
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
        if (id == -1 || !append_songs(id, paths))
        {
            return false;
        }
    }
    if (!db_.commit())
    {
        LOG_ERROR("提交导入事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    rollback.cancel();
    return true;
}

void database_manager::finish_import()
{
    QSqlQuery query(db_);
    if (!query.exec("DROP TABLE IF EXISTS ImportedSources"))
    {
        LOG_WARN("清除导入标记失败 {}", query.lastError().text().toStdString());
    }
}

bool database_manager::save_playlists(const QMap<qint64, Playlist>& playlists, QList<qint64>& changed_ids)
{
    changed_ids.clear();
    if (!db_.transaction())
    {
        LOG_ERROR("开启数据库事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    auto rollback = make_scoped_exit([&]
    {
        db_.rollback();
        changed_ids.clear();
    });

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
            const qint64 song_id = link != existing.constEnd() ? link->song_id : get_or_create_song_id(path);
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
            changed_ids.append(playlist_id);
        }
    }

    if (!db_.commit())
    {
        LOG_ERROR("提交播放列表修改失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    rollback.cancel();
    return true;
}

QStringList database_manager::pending_scan_paths()
{
    QSqlQuery query(db_);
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
    read_completed(query, "读取待扫描歌曲");
    return paths;
}

bool database_manager::reset_scan_results(const QStringList& file_paths)
{
    if (!db_.transaction())
    {
        LOG_ERROR("开启重新扫描事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    auto rollback = make_scoped_exit([&] { db_.rollback(); });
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
    if (!db_.commit())
    {
        LOG_ERROR("提交重新扫描标记失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    rollback.cancel();
    return true;
}

bool database_manager::update_scan_results(const QMap<QString, scanned_song>& results, QMap<QString, scanned_song>& updated)
{
    updated.clear();
    if (!db_.transaction())
    {
        LOG_ERROR("开启扫描结果事务失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    auto rollback = make_scoped_exit([&]
    {
        db_.rollback();
        updated.clear();
    });
    QSqlQuery query(db_);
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
            updated.insert(it.key(), it.value());
        }
    }
    if (!db_.commit())
    {
        LOG_ERROR("提交扫描结果失败 {}", db_.lastError().text().toStdString());
        return false;
    }
    rollback.cancel();
    return true;
}

void database_manager::increment_play_count(const QString& file_path)
{
    // 已从音乐库删除的歌曲没有记录，不重新加入。
    QSqlQuery query(db_);
    query.prepare("UPDATE Songs SET play_count = play_count + 1 WHERE file_path = :path");
    query.bindValue(":path", file_path);
    if (!query.exec())
    {
        LOG_WARN("更新播放次数失败 {} {}", file_path.toStdString(), query.lastError().text().toStdString());
    }
}
