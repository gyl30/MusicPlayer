#include <QtTest>
#include <atomic>
#include <QSemaphore>
#include <QSqlQuery>
#include <QTemporaryDir>
#include "database_manager.h"
#include "playlist_manager.h"
#include "library_maintenance.h"
#include "folder_sync.h"

class database_jobs_tests : public QObject
{
    Q_OBJECT
    QTemporaryDir temp_;

private slots:
    void init()
    {
        QVERIFY(temp_.isValid());
        qputenv("XDG_DATA_HOME", temp_.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", temp_.path().toUtf8());
        QCoreApplication::setApplicationName("writer-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    }

    void measurement_batch()
    {
        database_manager db;
        QVERIFY(db.initialize());
        QTemporaryFile a, b;
        QVERIFY(a.open() && b.open());
        QVERIFY(db.add_songs_to_library({a.fileName(), b.fileName()}));
        QList<measured_track> batch;
        QSqlQuery query("SELECT song_id,file_path FROM Songs ORDER BY song_id");
        while (query.next())
        {
            const auto path = query.value(1).toString();
            recording_info m;
            m.modified = QFileInfo(path).lastModified().toMSecsSinceEpoch();
            m.hash = QByteArray(64, 'a');
            batch.append({query.value(0).toLongLong(), path, {}, 0, m});
        }
        query.finish();
        QCOMPARE(batch.size(), 2);
        QVERIFY(query.exec(QString("CREATE TRIGGER reject_measurement BEFORE INSERT ON Measurements "
                                   "WHEN NEW.song_id=%1 BEGIN SELECT RAISE(ABORT,'reject'); END").arg(batch.last().id)));
        qsizetype saved = -1;
        const auto done = [&](const QList<measured_track>& rows) { saved = rows.size(); };
        db.store_measurements(batch, done);
        QTRY_COMPARE(saved, 0);
        QVERIFY(query.exec("SELECT COUNT(*) FROM Measurements"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 0);
        query.finish();
        QVERIFY(query.exec("DROP TRIGGER reject_measurement"));
        batch.append(batch.last());
        ++batch.last().info.bytes;
        batch[1].id = batch.first().id;
        db.store_measurements(batch, done);
        QTRY_COMPARE(saved, 1);
        QVERIFY(query.exec("SELECT song_id FROM Measurements"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toLongLong(), batch.first().id);
        QVERIFY(!query.next());
    }

    void pending_edits()
    {
        QSemaphore started, resume;
        std::atomic_bool timeout = false;
        {
            database_manager db;
            QVERIFY(db.initialize());
            QVERIFY(db.add_songs_to_library({"old", "reset", "other", "keep", "merge"}));
            connect(&db, &database_manager::scan_requested, &db, [&]
            {
                started.release();
                timeout = !resume.tryAcquire(1, 5000);
            }, Qt::ConnectionType(Qt::DirectConnection | Qt::SingleShotConnection));
            db.request_scan();
            QVERIFY(started.tryAcquire(1, 3000));
            for (int i = 0; i < 256; ++i)
            {
                db.queue_play_count("old");
                db.queue_play_count("merge");
                db.queue_play_count("reset");
            }
            db.queue_play_count("keep");
            db.save_scan_results({"old", "reset", "other"}, {{"old", {1000, "旧", {}, {}}},
                                                            {"reset", {2000, "旧", {}, {}}},
                                                            {"other", {3000, "保留", {}, {}}}});
            QList<qint64> affected;
            QVERIFY(QSqlQuery().exec("CREATE TRIGGER reject_delete BEFORE DELETE ON Songs WHEN OLD.file_path='other' "
                                     "BEGIN SELECT RAISE(ABORT,'reject'); END"));
            QVERIFY(!db.delete_songs({"other"}, affected));
            QCOMPARE(db.delete_songs({"old", "old"}, affected), std::optional<int>(1));
            QCOMPARE(db.delete_songs({"old"}, affected), std::optional<int>(0));
            QList<track_id> restored;
            QVERIFY(db.undo_removal(affected, restored));
            QCOMPARE(restored.size(), 1);
            QSqlQuery plays("SELECT play_count FROM Songs WHERE file_path='old'");
            QVERIFY(plays.next());
            QCOMPARE(plays.value(0).toInt(), 256);
            plays.finish();
            QVERIFY(db.delete_songs({"old"}, affected));
            QVERIFY(db.add_songs_to_library({"old"}));
            db.queue_play_count("old");
            QVERIFY(db.reset_scan_results({"reset"}));
            QVERIFY(db.merge_recordings("keep", "merge", affected));
            QSqlQuery query("SELECT play_count FROM Songs WHERE file_path='keep'");
            QVERIFY(query.next());
            QCOMPARE(query.value(0).toInt(), 257);
            query.finish();
            resume.release();
        }
        QVERIFY(!timeout);
        QVERIFY(QSqlDatabase::connectionNames().isEmpty());
        database_manager db;
        QVERIFY(db.initialize());
        QSqlQuery query("SELECT file_path,play_count,title FROM Songs ORDER BY file_path");
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toString(), "keep");
        QCOMPARE(query.value(1).toInt(), 257);
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toString(), "old");
        QCOMPARE(query.value(1).toInt(), 1);
        QVERIFY(query.value(2).isNull());
        QVERIFY(query.next());
        QCOMPARE(query.value(2).toString(), "保留");
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toString(), "reset");
        QCOMPARE(query.value(1).toInt(), 256);
        QVERIFY(query.value(2).isNull());
        QVERIFY(!query.next());
    }

    void partial_folder_availability()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto a = dir.filePath("first.bin");
        const auto b = dir.filePath("second.bin");
        const auto other = dir.filePath("offline/song.wav");
        QVERIFY(QFile(a).open(QIODevice::WriteOnly));
        database_manager db;
        QVERIFY(db.initialize());
        QVERIFY(db.add_songs_to_library({a, b, other}));
        QList<qsizetype> unavailable;
        folder_sync sync(&db, this);
        connect(&sync, &folder_sync::synchronized, this, [&](const auto& changes)
        {
            unavailable.append(changes.unavailable_count);
        });
        sync.request(true);
        QTRY_COMPARE(unavailable, QList<qsizetype>{2});
        QVERIFY(QFile::rename(a, b));
        sync.added({b});
        QTRY_COMPARE(unavailable, QList<qsizetype>({2, 2}));
        QVERIFY(QFile(a).open(QIODevice::WriteOnly));
        sync.added({a});
        QTRY_COMPARE(unavailable, QList<qsizetype>({2, 2, 1}));
        QCOMPARE(db.get_library_songs().size(), 3);
    }

    void rename_among_offline_tracks()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto before = dir.filePath("🎵.wav");
        const auto after = dir.filePath("改名.wav");
        const auto other = dir.filePath("Ａ.wav");
        QVERIFY(QFile(before).open(QIODevice::WriteOnly));
        QVERIFY(QFile(other).open(QIODevice::WriteOnly));
        QStringList paths;
        for (int i = 0; i < 1023; ++i) paths.append(dir.filePath(QString::number(i) + ".wav"));
        paths << other << before;
        database_manager db;
        QVERIFY(db.initialize());
        QList<track_id> ids;
        QVERIFY(db.add_songs_to_library(paths, &ids));
        QCOMPARE(ids.size(), paths.size());

        folder_sync sync(&db, this);
        folder_changes result;
        connect(&sync, &folder_sync::synchronized, this, [&](const auto& changes) { result = changes; });
        sync.request(true);
        QTRY_COMPARE(result.unavailable_count, 1023);
        QVERIFY(QFile::rename(before, after));
        sync.request(true);
        QTRY_COMPARE(result.renamed.value(before), after);
        QCOMPARE(result.original_ids.value(before), ids.last());
        QCOMPARE(result.unavailable_count, 1023);
    }

    void removing_last_file_preserves_matching_prefix()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto first = dir.filePath("01-保留.wav");
#ifdef Q_OS_UNIX
        const auto last = dir.path() + "/:删除.wav";
#else
        const auto last = dir.filePath("02-删除.wav");
#endif
        QVERIFY(QFile(first).open(QIODevice::WriteOnly));
        QVERIFY(QFile(last).open(QIODevice::WriteOnly));
        database_manager db;
        QVERIFY(db.initialize());
        QVERIFY(db.add_songs_to_library({last, first}));

        folder_sync sync(&db, this);
        QStringList files;
        connect(&sync, &folder_sync::synchronized, this, [&](const folder_changes& changes)
        {
            files = changes.folders.value(dir.path()).files.keys();
        });
        sync.request(true);
        QTRY_COMPARE(files, QStringList({first, last}));
        QVERIFY(QFile::remove(last));
        sync.request(true);
        QTRY_COMPARE(files, QStringList{first});
        QCOMPARE(db.get_library_songs().size(), 1);
        QVERIFY(QFile::remove(first));
        sync.request(true);
        QTRY_VERIFY(files.isEmpty());
        QVERIFY(db.get_library_songs().isEmpty());
    }

    void audio_filenames()
    {
        QStringList names{"", "封面.jpg", "曲目.mp3.bak", "mp4", "a.Mp3", ".flac"};
        for (const auto& pattern : kAudioFilePatterns)
            names.append("测试.01" + pattern.mid(1).toUpper());
        for (const auto& name : names)
            QCOMPARE(is_audio_filename(name), QDir::match(kAudioFilePatterns, name));
    }

    void stale_folder_removal()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("song.wav");
        QVERIFY(QFile(path).open(QIODevice::WriteOnly));
        database_manager db;
        QVERIFY(db.initialize());
        QList<track_id> ids;
        QVERIFY(db.add_songs_to_library({path}, &ids));
        QCOMPARE(ids.size(), 1);
        folder_changes stale;
        {
            folder_sync initial(&db, this);
            connect(&initial, &folder_sync::synchronized, this, [&](const auto& changes) { stale = changes; });
            initial.request(true);
            QTRY_VERIFY(!stale.folders.isEmpty());
        }
        QList<folder_track> songs;
        QByteArray before;
        QVERIFY(database_manager::folder_inputs(db.database_path(), songs, before, {dir.path()}));
        QCOMPARE(songs.size(), 1);
        QCOMPARE(songs.first().path, path);
        QCOMPARE(songs.first().id, ids.first());
        QVERIFY(QFile::remove(path));
        QVERIFY(stale.confirmed_missing(path));
        stale.removed.append(path);
        stale.original_ids.insert(path, ids.first());
        QList<qint64> affected;
        QVERIFY(db.delete_songs({path}, affected));
        QVERIFY(db.add_songs_to_library({path}));
        QVERIFY(!db.apply_folders(stale, before, "{}"));
        QCOMPARE(db.get_library_songs().size(), 1);
        QByteArray after;
        QVERIFY(database_manager::folder_inputs(db.database_path(), songs, after, {dir.path()}));
        QCOMPARE(after, before);
        QCOMPARE(songs.size(), 1);
        QCOMPARE(songs.first().path, path);
        QVERIFY(songs.first().id != ids.first());
    }

    void cleanup_snapshot()
    {
        database_manager db;
        QVERIFY(db.initialize());
        const auto list = db.create_playlist("测试").id;
        const auto restored = temp_.filePath("restored.wav");
        const QStringList paths{restored, "changed", "readded", "missing"};
        QList<track_id> ids;
        QVERIFY(db.add_songs_to_library(paths, &ids));
        QCOMPARE(ids.size(), paths.size());
        QList<maintenance_song> snapshot;
        for (int i = 0; i < paths.size(); ++i) snapshot.append({ids[i], paths[i], {}});

        // 模拟确认期间恢复文件、新增引用以及原路径重新导入。
        QVERIFY(QFile(restored).open(QIODevice::WriteOnly));
        QVERIFY(db.add_songs_to_playlist(list, {"changed"}));
        QList<qint64> affected;
        QVERIFY(db.delete_songs({"readded"}, affected));
        QVERIFY(db.add_songs_to_library({"readded"}));
        int replies = 0;
        db.maintain(maintenance_action::clean_library, snapshot, paths, [&](bool ok, const auto& changed)
        {
            ++replies;
            QVERIFY(ok);
            QCOMPARE(changed.size(), 1);
            QCOMPARE(changed.first().path, QString("missing"));
        });
        QCOMPARE(replies, 0);
        QTRY_COMPARE(replies, 1);
        QCOMPARE(db.get_library_songs().size(), 3);
        QCOMPARE(db.get_playlist_with_songs(list).songs.size(), 1);
    }

    void cleanup_rollback()
    {
        database_manager db;
        QVERIFY(db.initialize());
        const QStringList paths{"first", "second"};
        QList<track_id> ids;
        QVERIFY(db.add_songs_to_library(paths, &ids));
        QCOMPARE(ids.size(), 2);
        QVERIFY(QSqlQuery().exec("CREATE TRIGGER reject_cleanup BEFORE DELETE ON Songs WHEN OLD.file_path='second' "
                                 "BEGIN SELECT RAISE(ABORT,'reject'); END"));
        const QList<maintenance_song> snapshot{{ids[0], "first", {}}, {ids[1], "second", {}}};
        bool finished = false;
        db.maintain(maintenance_action::clean_library, snapshot, paths, [&](bool ok, const auto&)
        {
            finished = true;
            QVERIFY(!ok);
        });
        QTRY_VERIFY(finished);
        QCOMPARE(db.get_library_songs().size(), 2);
    }

    void async_import()
    {
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        const auto list = manager.get_all_playlists().first().id;
        QVERIFY(QSqlQuery().exec("CREATE TRIGGER reject_import BEFORE INSERT ON Songs WHEN NEW.file_path='fail' "
                                 "BEGIN SELECT RAISE(ABORT,'reject'); END"));
        QSignalSpy changes(&manager, &playlist_manager::songs_changed_in_playlist);
        QSignalSpy finished(&manager, &playlist_manager::add_songs_finished);
        auto library = manager.add_songs_to_library_async({"a", "a"});
        auto playlist = manager.add_songs_to_playlist_async(list, {"b", "a", "b"});
        auto rejected = manager.add_songs_to_playlist_async(list, {"rollback", "fail"});
        auto missing = manager.add_songs_to_playlist_async(-1, {"orphan"});
        QVERIFY(finished.isEmpty());
        QTRY_COMPARE(finished.size(), 4);
        QCOMPARE(finished[0], QVariantList({library, true, 1}));
        QCOMPARE(finished[1], QVariantList({playlist, true, 2}));
        QCOMPARE(finished[2], QVariantList({rejected, false, 0}));
        QCOMPARE(finished[3], QVariantList({missing, false, 0}));
        QCOMPARE(changes.size(), 1);
        QCOMPARE(manager.get_library_songs().size(), 2);
        const auto songs = manager.get_playlist_by_id(list).songs;
        QCOMPARE(songs.size(), 2);
        QCOMPARE(songs.first().file_path, "b");
        QCOMPARE(songs.last().file_path, "a");
    }

    void import_shutdown()
    {
        {
            playlist_manager manager;
            QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
            manager.add_songs_to_library_async({"a", "b"});
            manager.queue_play_count("b");
        }
        database_manager reopened;
        QVERIFY(reopened.initialize());
        QSqlQuery q("SELECT play_count FROM Songs WHERE file_path='b'");
        QVERIFY(q.next());
        QCOMPARE(q.value(0).toInt(), 1);
    }
};

QTEST_MAIN(database_jobs_tests)
#include "database_jobs_tests.moc"
