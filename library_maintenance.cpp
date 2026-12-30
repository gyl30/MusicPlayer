#include "library_maintenance.h"
#include "database_manager.h"
#include "confirm_dialog.h"
#include "scoped_exit.h"
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMessageBox>
#include <QPointer>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>

namespace
{
using candidates = std::optional<QList<maintenance_song>>;

candidates inspect_files(const QString& file, maintenance_action action, const std::optional<QStringList>& selected)
{
    QList<maintenance_song> songs;
    {
        const auto name = QUuid::createUuid().toString();
        DEFER(QSqlDatabase::removeDatabase(name));
        auto db = QSqlDatabase::addDatabase("QSQLITE", name);
        db.setDatabaseName(file);
        db.setConnectOptions("QSQLITE_OPEN_READONLY");
        if (!db.open()) return {};
        QSqlQuery query(db);
        query.setForwardOnly(true);
        if (selected)
        {
            if (!query.prepare("SELECT song_id FROM Songs WHERE file_path=?")) return {};
            for (const auto& path : *selected)
            {
                query.bindValue(0, path);
                if (!query.exec()) return {};
                if (query.next()) songs.append({query.value(0).toLongLong(), path, {}});
                if (query.lastError().isValid()) return {};
            }
        }
        else if (action == maintenance_action::rescan)
        {
            if (!query.exec("SELECT song_id,file_path FROM Songs")) return {};
            while (query.next()) songs.append({query.value(0).toLongLong(), query.value(1).toString(), {}});
        }
        else
        {
            // 清理前确认曲库结构可读，仅提取路径和关联 ID。
            if (!query.exec("SELECT title FROM Songs LIMIT 0")) return {};
            const QString join = action == maintenance_action::clean_library ? " LEFT JOIN " : " JOIN ";
            if (!query.exec("SELECT s.song_id,s.file_path,p.playlist_id FROM Songs s" + join +
                            "PlaylistSongs p ON p.song_id=s.song_id ORDER BY s.song_id,p.playlist_id")) return {};
            while (query.next())
            {
                const auto id = query.value(0).toLongLong();
                if (songs.isEmpty() || songs.last().id != id) songs.append({id, query.value(1).toString(), {}});
                if (!query.isNull(2)) songs.last().playlists.append(query.value(2).toLongLong());
            }
        }
        if (query.lastError().isValid()) return {};
    }
    songs.removeIf([action](const auto& song) { return QFileInfo(song.path).isFile() != (action == maintenance_action::rescan); });
    return songs;
}

bool confirm_cleanup(QWidget* owner, maintenance_action action, const QList<maintenance_song>& songs)
{
    const bool library = action == maintenance_action::clean_library;
    if (songs.isEmpty())
    {
        if (library) QMessageBox::information(owner, "清理失效歌曲", "音乐库中没有失效的文件。");
        else QMessageBox::information(owner, "没有失效文件", "当前歌单没有需要清理的失效音乐文件。");
        return false;
    }
    qsizetype references = 0;
    for (const auto& song : songs) references += song.playlists.size();
    const auto message = library ?
        QString("音乐库中有 %1 个文件已不存在或无法访问，是否从音乐库和所有歌单中移除？").arg(songs.size()) :
        QString("将从所有歌单移除 %1 条失效记录。\n此操作只修改程序中的歌单，不会删除磁盘上的文件。是否继续？").arg(references);
    return confirm_action(owner, "清理失效歌曲", message, "移除");
}
}

library_maintenance::library_maintenance(database_manager* db, QObject* parent) : QObject(parent), db_(db) {}

void library_maintenance::cleanup(QWidget* owner, maintenance_action action)
{
    inspect(owner, action, std::nullopt);
}

bool library_maintenance::rescan(std::optional<QStringList> selected)
{
    if (db_->database_path().isEmpty()) return false;
    inspect(nullptr, maintenance_action::rescan, std::move(selected));
    return true;
}

void library_maintenance::inspect(QWidget* owner, maintenance_action action, std::optional<QStringList> selected)
{
    auto* watcher = new QFutureWatcher<candidates>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, action, owner = QPointer(owner)]
    {
        watcher->deleteLater();
        const auto songs = watcher->result();
        if (action != maintenance_action::rescan && !owner) return;
        if (!songs)
        {
            if (owner) QMessageBox::warning(owner, "读取失败", "音乐库读取失败，没有进行任何修改，请稍后重试。");
            else emit failed();
            return;
        }
        if (owner)
        {
            QPointer guard(this);
            if (!confirm_cleanup(owner, action, *songs) || !guard || !owner) return;
        }
        QStringList paths;
        for (const auto& song : *songs) paths.append(song.path);
        if (action == maintenance_action::clean_library) emit removing(paths);
        db_->maintain(action, *songs, paths, [this, action, owner](bool ok, const auto& changed)
        {
            if (!ok)
            {
                if (owner) warn_save_failed(owner, "清理结果未能保存");
                else emit failed();
                return;
            }
            if (action == maintenance_action::rescan)
            {
                db_->request_scan();
                return;
            }
            QStringList removed;
            QSet<qint64> lists;
            for (const auto& song : changed)
            {
                if (action == maintenance_action::clean_library) removed.append(song.path);
                for (auto id : song.playlists) lists.insert(id);
            }
            emit cleaned(removed, lists.values());
        });
    });
    watcher->setFuture(QtConcurrent::run(inspect_files, db_->database_path(), action, std::move(selected)));
}
