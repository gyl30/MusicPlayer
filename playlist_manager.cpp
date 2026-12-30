#include <QFile>
#include <QKeySequence>
#include <QTextStream>
#include <QFileInfo>
#include <algorithm>
#include <QStandardPaths>
#include <QCryptographicHash>
#include "log.h"
#include "playlist_manager.h"
#include "library_repository.h"
#include "playlist_catalog.h"
#include "track_store.h"
#include "track_paths.h"
#include "analysis/library_analysis.h"
#include "database_manager.h"
#include "song_scanner.h"
#include "folder_sync.h"
#include "library_maintenance.h"
#include "song_text.h"

playlist_manager::playlist_manager(QObject* parent)
    : QObject(parent), tracks_(std::make_shared<track_store>()), paths_(std::make_shared<track_paths>())
{
    library_ = new library_repository(this);
    connect(this, &playlist_manager::library_updated, this, [this](const library_changes& changes)
    {
        // 刷新歌单时会按新路径重新定位当前曲目，先同步路径表。
        paths_->apply(changes);
        if (changes.availability && (!changes.renamed.isEmpty() || !changes.removed.isEmpty()))
            emit paths_changed(changes.renamed, changes.removed);
    });
    const auto changed = [this] { ++revision_; };
    connect(this, &playlist_manager::songs_changed_in_playlist, this, changed);
    connect(this, &playlist_manager::playlist_removed, this, changed);
    connect(this, &playlist_manager::library_changed, this, changed);
    connect(this, &playlist_manager::library_changed, this, [this](const library_changes& changes)
    {
        if (changes.reset) tracks_->clear_metadata();
        emit library_updated(changes);
    });
    connect(this, &playlist_manager::songs_scanned, this, [this](const QMap<QString, scanned_song>& tags)
    {
        library_changes changes;
        changes.tags = tags;
        tracks_->library_updated(changes);
        emit library_updated(changes);
    });
    db_manager_ = new database_manager(this);
    analysis_ = new library_analysis(db_manager_, this);
    connect(analysis_, &library_analysis::merged, this, [this](const QString& removed, const QList<qint64>& playlists)
    {
        library_changes changes;
        changes.removed.append(removed);
        changes.memberships = !playlists.isEmpty();
        tracks_->library_updated(changes);
        for (const auto id : playlists) emit songs_changed_in_playlist(id);
        emit library_changed(changes);
    });
    folders_ = new folder_sync(db_manager_, this);
    connect(folders_, &folder_sync::failed, this, [this] { emit refresh_finished("音乐库刷新失败，请稍后重试"); });
    connect(folders_, &folder_sync::synchronized, this, [this](const folder_changes& changes, bool manual, const QList<track_id>& created)
    {
        library_changes update;
        update.added = created;
        update.renamed = changes.renamed;
        update.removed = changes.removed;
        update.availability = true;
        update.reset = !changes.modified.isEmpty();
        tracks_->library_updated(update);
        if (changes.changed() || manual) db_manager_->request_scan();
        emit library_changed(update);
        if (changes.changed()) analysis_->invalidate();
        if (manual)
        {
            auto message = QString("已刷新音乐库，新增 %1 首，移除 %2 首，重命名 %3 首")
                               .arg(changes.added.size()).arg(changes.removed.size()).arg(changes.renamed.size());
            if (!changes.unavailable.isEmpty()) message += QString("，另有 %1 首暂不可用").arg(changes.unavailable.size());
            emit refresh_finished(message);
        }
    });
    maintenance_ = new library_maintenance(db_manager_, this);
    connect(maintenance_, &library_maintenance::removing, this, &playlist_manager::songs_about_to_be_removed);
    connect(maintenance_, &library_maintenance::failed, this, [this] { emit refresh_finished("歌曲信息未能更新"); });
    connect(maintenance_, &library_maintenance::cleaned, this, [this](const QStringList& removed, const QList<qint64>& playlists)
    {
        library_changes changes;
        analysis_->invalidate();
        changes.removed = removed;
        changes.memberships = !playlists.isEmpty();
        tracks_->library_updated(changes);
        for (auto id : playlists) emit songs_changed_in_playlist(id);
        emit library_changed(changes);
    });
    scanner_ = new song_scanner(this);
    connect(db_manager_, &database_manager::scan_requested, scanner_, &song_scanner::enqueue, Qt::DirectConnection);
    connect(db_manager_, &database_manager::scan_invalidated, scanner_, &song_scanner::invalidate);
    connect(scanner_, &song_scanner::songs_scanned, this, [this](QMap<QString, scanned_song> results)
    {
        const auto paths = results.keys();
        scanner_->filter_invalidated(results);
        db_manager_->save_scan_results(paths, results);
    }, Qt::QueuedConnection);
    connect(db_manager_, &database_manager::scan_finished, this, [this](const QStringList& paths, QMap<QString, scanned_song> updated)
    {
        scanner_->filter_invalidated(updated);
        if (!updated.isEmpty())
        {
            emit songs_scanned(updated);
            analysis_->schedule();
        }
        scanner_->acknowledge(paths);
    }, Qt::QueuedConnection);
}

playlist_manager::~playlist_manager() { analysis_->cancel(); scanner_->shutdown(); }

library_load_result playlist_manager::initialize_and_load()
{
    if (!db_manager_->initialize())
    {
        LOG_ERROR("数据库管理器初始化失败");
        return library_load_result::database_unreadable;
    }
    const bool migrated = perform_migration();
    tracks_->prepare_library(*paths_);
    folders_->start();
    bool readable = false;
    if (migrated && get_all_playlists(&readable).isEmpty() && readable)
    {
        LOG_WARN("没有播放列表 创建默认列表");
        create_new_playlist("默认列表");
    }
    db_manager_->request_scan();
    if (analysis_->mode() != normalization::off) analysis_->start(false);
    return migrated ? library_load_result::loaded : library_load_result::migration_failed;
}

static QList<Playlist> parse_legacy_playlists(const QByteArray& content)
{
    QList<Playlist> playlists;
    Playlist current;
    const auto finalize_current = [&]
    {
        if (!current.name.isEmpty())
        {
            playlists.append(current);
        }
        current = Playlist();
    };
    QTextStream in(content);
    while (!in.atEnd())
    {
        const QString line = in.readLine().trimmed();
        if (line.startsWith("[PLAYLIST_ID]"))
        {
            finalize_current();
        }
        else if (line.startsWith("[PLAYLIST_NAME]"))
        {
            current.name = line.mid(15);
        }
        else if (!line.isEmpty())
        {
            // 文件可能在暂时没有挂载的磁盘上，不检查是否存在。
            current.songs.append({line, QFileInfo(line).fileName()});
        }
    }
    finalize_current();
    return playlists;
}

static QString unused_backup_path(const QString& path)
{
    QString backup = path + ".bak";
    for (int i = 1; QFileInfo::exists(backup); ++i)
    {
        backup = QString("%1.bak.%2").arg(path).arg(i);
    }
    return backup;
}

bool playlist_manager::perform_migration()
{
    const QString old_playlist_path = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/playlists.txt";
    QFile old_file(old_playlist_path);
    if (!old_file.exists())
    {
        return true;
    }

    LOG_INFO("检测到旧的播放列表文本文件 开始迁移到数据库");

    if (!old_file.open(QIODevice::ReadOnly))
    {
        LOG_ERROR("无法打开旧的播放列表文件进行迁移 {}", old_file.errorString().toStdString());
        return false;
    }
    const QByteArray content = old_file.readAll();
    if (old_file.error() != QFileDevice::NoError)
    {
        LOG_ERROR("读取旧的播放列表文件失败 {}", old_file.errorString().toStdString());
        return false;
    }
    old_file.close();

    const QString source_id = QString::fromLatin1(QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex());
    if (!db_manager_->import_playlists(parse_legacy_playlists(content), source_id))
    {
        LOG_ERROR("数据迁移失败 保留旧文件等待下次重试");
        return false;
    }
    LOG_INFO("数据迁移完成");

    const QString backup_playlist_path = unused_backup_path(old_playlist_path);
    if (!old_file.rename(backup_playlist_path))
    {
        LOG_ERROR("备份旧的播放列表文件失败 {}", old_file.errorString().toStdString());
        return true;
    }
    db_manager_->finish_import();
    LOG_INFO("旧的播放列表文件已成功备份到 {}", backup_playlist_path.toStdString());
    return true;
}

QList<Playlist> playlist_manager::get_all_playlists(bool* ok) const { return db_manager_->get_all_playlist_summaries(ok); }

Playlist playlist_manager::get_playlist_by_id(qint64 id) const { return db_manager_->get_playlist_with_songs(id); }

void playlist_manager::queue_play_count(const QString& file_path) { db_manager_->queue_play_count(file_path); }

void playlist_manager::increment_play_count(const QString& file_path) { db_manager_->increment_play_count(file_path); }

bool playlist_manager::create_new_playlist(const QString& name)
{
    LOG_INFO("创建新播放列表 名称 {}", name.toStdString());
    Playlist new_playlist = db_manager_->create_playlist(name);
    if (new_playlist.id != -1)
    {
        emit playlist_added(new_playlist);
        return true;
    }
    return false;
}

bool playlist_manager::delete_playlist(qint64 id)
{
    LOG_INFO("删除播放列表 id {}", id);
    if (db_manager_->get_all_playlist_summaries().count() <= 1)
    {
        LOG_WARN("试图删除最后一个播放列表 操作不允许");
        return false;
    }
    if (!db_manager_->delete_playlist(id))
    {
        return false;
    }
    emit playlist_removed(id);
    emit library_updated(library_changes::links());
    return true;
}

bool playlist_manager::add_songs_to_playlist(qint64 playlist_id, const QStringList& file_paths)
{
    LOG_INFO("向播放列表id {} 添加 {} 首歌曲", playlist_id, file_paths.count());
    QList<track_id> added, created;
    if (!db_manager_->add_songs_to_playlist(playlist_id, file_paths, &added, &created)) return false;
    if (!created.isEmpty()) folders_->added(file_paths);
    songs_added(playlist_id, added, created);
    return true;
}

bool playlist_manager::remove_songs_from_playlist(qint64 playlist_id, const QList<int>& song_indices)
{
    LOG_INFO("从播放列表id {} 移除 {} 首歌曲", playlist_id, song_indices.count());
    if (song_indices.size() == 1)
    {
        auto id = playlist_catalog::member_at(playlist_id, song_indices.first());
        return id && remove_playlist_links(playlist_id, {*id});
    }
    const auto ids = playlist_catalog::song_ids(playlist_id);
    if (!ids) return false;
    QList<qint64> removed;
    for (const auto index : song_indices)
    {
        if (index < 0 || index >= ids->size()) return false;
        removed.append(ids->at(index));
    }
    if (!removed.isEmpty() && !playlist_catalog::read(removed.first())) return false;
    return remove_playlist_links(playlist_id, removed);
}

transfer_result playlist_manager::transfer_songs(const playlist_transfer& request)
{
    QMap<qint64, playlist_delta> changes;
    const auto result = db_manager_->transfer_songs(request, changes);
    if (result == transfer_result::success && !changes.isEmpty())
    {
        for (auto it = changes.cbegin(); it != changes.cend(); ++it) emit songs_changed_in_playlist(it.key(), it.value());
        emit library_updated(library_changes::links());
    }
    return result;
}

static QString removal_message(qsizetype count)
{
    return QString("已移除 %1 首，%2 秒内按 %3 撤销")
        .arg(count).arg(database_manager::undo_seconds).arg(QKeySequence(QKeySequence::Undo).toString(QKeySequence::NativeText));
}

bool playlist_manager::remove_playlist_links(qint64 playlist_id, const QList<qint64>& ids)
{
    if (ids.isEmpty()) return true;
    if (!db_manager_->unlink_songs(playlist_id, ids)) return false;
    emit songs_changed_in_playlist(playlist_id, {{}, ids});
    emit refresh_finished(removal_message(ids.size()));
    emit library_updated(library_changes::links());
    return true;
}

bool playlist_manager::rename_playlist(qint64 id, const QString& new_name)
{
    if (new_name.isEmpty())
    {
        LOG_WARN("试图使用空名称重命名播放列表");
        return false;
    }
    LOG_INFO("将播放列表id {} 重命名为 {}", id, new_name.toStdString());
    if (!db_manager_->rename_playlist(id, new_name))
    {
        return false;
    }
    emit playlist_renamed(id, new_name);
    emit library_updated(library_changes::links());
    return true;
}

bool playlist_manager::sort_playlist(qint64 id)
{
    LOG_INFO("排序播放列表 id {}", id);
    Playlist playlist = db_manager_->get_playlist_with_songs(id);
    if (playlist.id == -1)
    {
        return false;
    }

    QList<Song> sorted;
    for (const qsizetype index : sorted_song_order(playlist.songs))
    {
        sorted.append(playlist.songs[index]);
    }
    playlist.songs = sorted;

    return save_playlists({{id, playlist}});
}

bool playlist_manager::save_playlists(const QMap<qint64, Playlist>& playlists)
{
    QList<qint64> changed_ids;
    auto changes = library_changes::links();
    if (!db_manager_->save_playlists(playlists, changed_ids, &changes.added))
    {
        return false;
    }
    db_manager_->request_scan();
    if (!changes.added.isEmpty()) folders_->request();
    tracks_->library_updated(changes);
    for (qint64 id : changed_ids) emit songs_changed_in_playlist(id);
    if (!changed_ids.isEmpty()) emit library_updated(changes);
    return true;
}

QList<LibrarySong> playlist_manager::get_library_songs(bool* ok) const { return db_manager_->get_library_songs(ok); }

bool playlist_manager::add_songs_to_library(const QStringList& file_paths)
{
    LOG_INFO("向音乐库导入 {} 首歌曲", file_paths.count());
    QList<track_id> created;
    if (!db_manager_->add_songs_to_library(file_paths, &created)) return false;
    if (!created.isEmpty()) folders_->added(file_paths);
    songs_added({}, {}, created);
    return true;
}

quint64 playlist_manager::add_songs_to_playlist_async(qint64 playlist_id, const QStringList& paths)
{
    return add_songs_async(playlist_id, paths);
}

quint64 playlist_manager::add_songs_to_library_async(const QStringList& paths)
{
    return add_songs_async(std::nullopt, paths);
}

quint64 playlist_manager::add_songs_async(std::optional<qint64> playlist_id, const QStringList& paths)
{
    const auto request = ++next_request_;
    db_manager_->add_songs_async(playlist_id, paths,
        [this, playlist_id, request, paths, revision = revision_](bool ok, const auto& added, const auto& created)
    {
        if (ok && !created.isEmpty()) folders_->added(paths);
        if (ok) songs_added(playlist_id, added, created, revision != revision_);
        emit add_songs_finished(request, ok, playlist_id ? added.size() : created.size());
    });
    return request;
}

void playlist_manager::songs_added(std::optional<qint64> playlist_id, const QList<qint64>& added, const QList<track_id>& created, bool refresh)
{
    db_manager_->request_scan();
    library_changes changes;
    changes.added = created;
    changes.memberships = !added.isEmpty();
    if (refresh) changes = library_changes::reload();
    tracks_->library_updated(changes);
    if (!playlist_id) emit library_changed(changes);
    else if (!added.isEmpty())
    {
        emit songs_changed_in_playlist(*playlist_id, refresh ? playlist_delta{} : playlist_delta{added, {}});
        emit library_updated(changes);
    }
}

bool playlist_manager::rescan_library() { return maintenance_->rescan(); }

bool playlist_manager::rescan_songs(QStringList paths) { return maintenance_->rescan(std::move(paths)); }

bool playlist_manager::delete_songs_from_library(const QStringList& file_paths)
{
    LOG_INFO("从音乐库删除 {} 首歌曲", file_paths.count());
    emit songs_about_to_be_removed(file_paths);
    QList<qint64> affected_ids;
    const auto removed = db_manager_->delete_songs(file_paths, affected_ids);
    if (!removed) return false;
    if (*removed == 0) return true;
    library_changes changes;
    analysis_->invalidate();
    changes.removed = file_paths;
    changes.memberships = !affected_ids.isEmpty();
    tracks_->library_updated(changes);
    for (qint64 id : affected_ids) emit songs_changed_in_playlist(id);
    emit library_changed(changes);
    emit refresh_finished(removal_message(*removed));
    return true;
}

void playlist_manager::undo_removal()
{
    QList<qint64> playlists;
    library_changes changes;
    if (!db_manager_->undo_removal(playlists, changes.added))
    {
        emit refresh_finished("歌单或音乐库已更改，无法撤销移除");
        return;
    }
    if (playlists.isEmpty() && changes.added.isEmpty()) return;
    changes.memberships = !playlists.isEmpty();
    if (!changes.added.isEmpty())
    {
        analysis_->invalidate();
        tracks_->library_updated(changes);
        db_manager_->request_scan();
    }
    for (const auto id : playlists) emit songs_changed_in_playlist(id);
    if (changes.added.isEmpty()) emit library_updated(changes);
    else emit library_changed(changes);
    emit refresh_finished("已撤销移除");
}

void playlist_manager::refresh_folders() { folders_->request(true); }

void playlist_manager::watch_folder(const QString& folder) { folders_->include(folder); }
