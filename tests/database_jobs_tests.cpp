#include <QtTest>
#include <atomic>
#include <QSemaphore>
#include <QSqlQuery>
#include <QTemporaryDir>
#include "database_manager.h"
#include "playlist_manager.h"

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

    void pending_edits()
    {
        QSemaphore started, resume;
        std::atomic_bool timeout = false;
        {
            database_manager db;
            QVERIFY(db.initialize());
            QVERIFY(db.add_songs_to_library({"old", "reset", "other", "keep", "merge"}));
            // 停在扫描请求的接收端，确定后续写入都还在排队。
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
