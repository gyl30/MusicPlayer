#include <QtTest>
#include <QtEndian>
#include <QProcess>
#include "app_settings.h"
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTreeWidget>
#include "folder_sync.h"
#include "playlist_catalog.h"
#include "playlist_model.h"
#include "track_store.h"
#include "track_paths.h"
#include "library_repository.h"
#include "library_maintenance.h"
#include <QAbstractItemModelTester>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QDir>
#include <QFileInfo>
#include <QListWidget>
#include <QMessageBox>
#include <QSystemTrayIcon>
#include <QPushButton>
#include <QSlider>
#include <QScrollBar>
#include <QFileDialog>
#include <QLineEdit>
#include <QLabel>
#include <QMouseEvent>
#include <QPropertyAnimation>
#include <QIcon>
#include <QMenu>
#include <QToolButton>
#include <QPainter>
#include <QPaintEngine>
#include "app_frame.h"
#include "app_theme.h"
#include "default_cover.h"
#include "volumemeter.h"
#include "lyrics_widget.h"
#include "lyrics_parser.h"
#include "scrolling_text_label.h"
#include "music_library_view.h"
#include "quick_editor.h"
#include "song_delegate.h"
#include "song_text.h"
#include "tag_text.h"
#include "themed_icon.h"
#include <cmath>
#include <limits>
#include <functional>
#include <atomic>
#include <functional>
#include "audio_decoder.h"
#include "audio_player.h"
#include "playback_controller.h"
#include "playlist_manager.h"
#include "database_manager.h"
#include "analysis/library_analysis.h"
#include "playlist_window.h"
#include "playback_queue.h"
#include "song_scanner.h"
#include "scoped_exit.h"
#include "log.h"
#include <sstream>
#include <utility>
#include <spdlog/sinks/ostream_sink.h>

extern "C"
{
#include <libavutil/log.h>
}

class playback_tests : public QObject
{
    Q_OBJECT

private:
    enum class handoff_action { normal, delay, replace };

    class paint_recorder : public QObject
    {
    public:
        QRegion painted;
        bool eventFilter(QObject*, QEvent* event) override
        {
            if (event->type() == QEvent::Paint) painted += static_cast<QPaintEvent*>(event)->region();
            return false;
        }
    };

    QTemporaryDir temp_;
    QString tone_;

    static auto use_disk_audio()
    {
        const auto driver = qgetenv("SDL_AUDIODRIVER");
        const auto output = qgetenv("SDL_DISKAUDIOFILE");
        qputenv("SDL_AUDIODRIVER", "disk");
        return make_scoped_exit([driver, output]
        {
            driver.isNull() ? qunsetenv("SDL_AUDIODRIVER") : qputenv("SDL_AUDIODRIVER", driver);
            output.isNull() ? qunsetenv("SDL_DISKAUDIOFILE") : qputenv("SDL_DISKAUDIOFILE", output);
        });
    }

    static auto preserve_theme()
    {
        return make_scoped_exit([style = qApp->styleSheet(), mode = qApp->property("theme"), font = qApp->font()]
        {
            if (qApp->font() != font) QApplication::setFont(font);
            qApp->setStyleSheet(style);
            qApp->setProperty("theme", mode);
        });
    }

    // 两种颜色的 WCAG 对比度。
    static double contrast_ratio(const QColor& left, const QColor& right)
    {
        const auto luminance = [](const QColor& color)
        {
            const auto linear = [](double value) { return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4); };
            return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
        };
        const double a = luminance(left);
        const double b = luminance(right);
        return (qMax(a, b) + 0.05) / (qMin(a, b) + 0.05);
    }

    // 列表背景透明，从窗口上截取才包含实际底色。
    static QImage viewport_image(const QTreeView* tree)
    {
        const QWidget* viewport = tree->viewport();
        return tree->window()->grab(QRect(viewport->mapTo(tree->window(), QPoint()), viewport->size())).toImage();
    }

    // 设置下一个窗口启动时使用的主题。
    static void save_theme(app_theme theme)
    {
        const char* name = theme == app_theme::dark ? "dark" : theme == app_theme::xp ? "xp" : theme == app_theme::mac ? "mac" : "light";
        app_settings().setValue("appearance/theme", name);
    }

    // 控件截图中与底色对比最强的像素，即文字笔画的对比度。
    static double text_contrast(const QImage& image, const QColor& background)
    {
        double best = 1;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x) best = qMax(best, contrast_ratio(image.pixelColor(x, y), background));
        }
        return best;
    }

    static bool save_picture(const QString& path, Qt::GlobalColor color)
    {
        QImage image(16, 16, QImage::Format_RGB32);
        image.fill(color);
        return image.save(path);
    }

    void encode(const QStringList& arguments)
    {
        QProcess process;
        process.start(FFMPEG_EXECUTABLE, QStringList{"-v", "error", "-y"} + arguments);
        QVERIFY(process.waitForFinished(10000));
        QVERIFY2(process.exitCode() == 0, process.readAllStandardError().constData());
    }

    // 点击“+”按钮，依次选择菜单项，并在随后的文件或文件夹对话框中选中 selection；返回各级菜单的项目文本。
    QList<QStringList> click_add_button(playlist_window& window, const QStringList& choices, const QString& selection)
    {
        const bool old = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        DEFER(QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, old));
        QList<QStringList> menus;
        QTimer interact;
        connect(&interact, &QTimer::timeout, &window, [&]
        {
            auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
            if (dialog != nullptr && dialog->isVisible())
            {
                if (dialog->directory().absolutePath() != temp_.path()) dialog->setDirectory(temp_.path());
                auto* name = dialog->findChild<QLineEdit*>("fileNameEdit");
                if (name != nullptr) name->setText(selection);
                QMetaObject::invokeMethod(dialog, "accept");
                return;
            }
            if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
            {
                if (menus.size() >= choices.size()) return;
                QStringList texts;
                for (auto* action : menu->actions()) texts.append(action->text());
                if (!menus.isEmpty() && menus.last() == texts) return;
                menus.append(texts);
                for (auto* action : menu->actions())
                {
                    if (action->text() == choices.value(menus.size() - 1)) menu->setActiveAction(action);
                }
                QTest::keyClick(menu, Qt::Key_Return);
            }
        });
        interact.start(100);
        QTimer::singleShot(4000, &window, []
        {
            while (auto* popup = QApplication::activePopupWidget()) popup->close();
            if (auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) dialog->reject();
        });
        window.findChild<QPushButton*>("addMusicButton")->click();
        return menus;
    }

    // 在主题按钮的菜单中选择名为 name 的主题，返回打开菜单时已勾选的项目。
    static QStringList choose_theme(playlist_window& window, const QString& name)
    {
        QStringList checked;
        QTimer::singleShot(0, &window, [&]
        {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menu == nullptr) return;
            for (auto* action : menu->actions())
            {
                if (action->isChecked()) checked.append(action->text());
                if (action->text() == name) menu->setActiveAction(action);
            }
            QTest::keyClick(menu, name.isEmpty() ? Qt::Key_Escape : Qt::Key_Return);
        });
        window.findChild<QPushButton*>("themeButton")->click();
        return checked;
    }

    int pending_durations()
    {
        QSqlQuery query("SELECT COUNT(DISTINCT s.song_id) FROM PlaylistSongs ps JOIN Songs s ON s.song_id = ps.song_id "
                        "WHERE s.duration_ms IS NULL");
        if (!query.next())
        {
            QTest::qFail("无法读取待探测歌曲数量", __FILE__, __LINE__);
            return -1;
        }
        return query.value(0).toInt();
    }

    QList<QVariantList> database_snapshot()
    {
        QList<QVariantList> rows;
        for (const QString& table : {QString("Songs"), QString("Playlists"), QString("PlaylistSongs"), QString("sqlite_sequence")})
        {
            rows.append(QVariantList{table});
            QSqlQuery query;
            if (!query.exec("SELECT * FROM " + table + " ORDER BY 1, 2"))
            {
                QTest::qFail("无法读取数据库快照", __FILE__, __LINE__);
                return {};
            }
            while (query.next())
            {
                QVariantList row;
                for (int i = 0; i < query.record().count(); ++i)
                {
                    row.append(query.value(i));
                }
                rows.append(row);
            }
        }
        return rows;
    }

    struct decode_result
    {
        pcm_format format;
        qint64 duration_ms = 0;
        std::vector<qint16> samples;
        QStringList errors;
        int finished = 0;

        double seconds() const { return static_cast<double>(samples.size()) / format.channels / format.sample_rate; }

        // 第一声道在 [from, to) 秒内的过零频率，用来判断音高即播放速度。
        double frequency(double from, double to) const
        {
            const auto channels = static_cast<size_t>(format.channels);
            const auto begin = static_cast<size_t>(from * format.sample_rate);
            const auto end = std::min(static_cast<size_t>(to * format.sample_rate), samples.size() / channels);
            int crossings = 0;
            for (size_t i = begin + 1; i < end; ++i)
            {
                if ((samples[(i - 1) * channels] < 0) != (samples[i * channels] < 0)) ++crossings;
            }
            return crossings / 2.0 / (to - from);
        }
    };

    // 不经音频设备解码到结束或出错。seek_ms 非负时，输出达到 seek_after 秒后跳转，只返回跳转后的内容。
    static void decode_all(const QString& file, decode_result& result, qint64 seek_ms = -1, double seek_after = 0)
    {
        std::atomic<bool> done{false};
        audio_decoder decoder;
        connect(&decoder, &audio_decoder::duration_ready, &decoder, [&](qint64, qint64 duration_ms, const pcm_format& format)
        {
            result.duration_ms = duration_ms;
            result.format = format;
            decoder.resume_decoding();
        }, Qt::DirectConnection);
        connect(&decoder, &audio_decoder::packet_ready, &decoder, [&](qint64, const std::shared_ptr<audio_packet>& packet)
        {
            if (packet == nullptr)
            {
                ++result.finished;
                done = true;
                return;
            }
            const auto* data = reinterpret_cast<const qint16*>(packet->data.data());
            result.samples.insert(result.samples.end(), data, data + packet->data.size() / sizeof(qint16));
            if (seek_ms >= 0 && result.seconds() >= seek_after)
            {
                decoder.seek(1, std::exchange(seek_ms, -1));
            }
        }, Qt::DirectConnection);
        connect(&decoder, &audio_decoder::seek_finished, &decoder, [&](qint64, qint64 actual_ms)
        {
            if (actual_ms < 0) result.errors.append("跳转失败");
            result.samples.clear();
            decoder.resume_decoding();
        }, Qt::DirectConnection);
        connect(&decoder, &audio_decoder::decoding_error, &decoder, [&](qint64, const QString& error)
        {
            result.errors.append(error);
            done = true;
        }, Qt::DirectConnection);
        decoder.start_decoding(1, file);
        QTRY_VERIFY_WITH_TIMEOUT(done.load(), 10000);
        decoder.shutdown();
    }

    // 生成 440 Hz 与 880 Hz 两段参数不同的 MP3 并按字节拼接。
    void encode_joined_mp3(const QString& path, const QStringList& first, const QStringList& second)
    {
        QByteArray joined;
        const QString part = temp_.filePath("joined-part.mp3");
        for (const auto& [frequency, options] : {std::pair{440, first}, std::pair{880, second}})
        {
            encode(QStringList{"-f", "lavfi", "-i", QString("sine=frequency=%1:sample_rate=44100:duration=2").arg(frequency)} + options +
                   QStringList{"-id3v2_version", "0", "-write_xing", "0", part});
            QFile file(part);
            QVERIFY(file.open(QFile::ReadOnly));
            joined += file.readAll();
        }
        QFile output(path);
        QVERIFY(output.open(QFile::WriteOnly));
        QCOMPARE(output.write(joined), joined.size());
    }

    // 生成 WavPack 文件，前 seconds 秒可以正常解码，之后的块头被破坏，读到时出错。
    void encode_broken_file(const QString& path, int seconds)
    {
        constexpr int kSampleRate = 44100;
        encode({"-f", "lavfi", "-i", QString("sine=frequency=440:sample_rate=%1:duration=%2").arg(kSampleRate).arg(seconds + 1), path});
        QFile file(path);
        QVERIFY(file.open(QFile::ReadWrite));
        const QByteArray content = file.readAll();
        // 块头第 16 字节起是该块第一个采样的序号。
        qsizetype header = content.indexOf("wvpk");
        while (header >= 0 && qFromLittleEndian<quint32>(content.constData() + header + 16) < quint32(seconds * kSampleRate))
        {
            header = content.indexOf("wvpk", header + 4);
        }
        QVERIFY(header > 0);
        QVERIFY(file.seek(header) && file.write("xxxx") == 4);
    }

    // 生成带标签的歌曲：每项为文件名、标题、歌手，返回路径。
    QStringList tagged_songs(const QList<QStringList>& songs)
    {
        QStringList paths;
        for (const auto& song : songs)
        {
            paths.append(temp_.filePath(song[0]));
            encode({"-i", tone_, "-t", "0.1", "-metadata", "title=" + song[1], "-metadata", "artist=" + song[2], paths.last()});
        }
        return paths;
    }

    // 在歌曲上打开右键菜单，菜单打开期间先执行 while_open，再选择菜单项（target 为子菜单中的歌单）。
    static void choose_song_menu_action(playlist_window& window, playlist_row* item, const QString& text, const QString& target = {},
                                        const std::function<void()>& while_open = {})
    {
        window.show();
        item->parent()->setExpanded(true);
        bool chosen = false;
        QTimer interact;
        connect(&interact, &QTimer::timeout, &window, [&]
        {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menu == nullptr) return;
            interact.stop();
            if (while_open) while_open();
            for (auto* action : menu->actions())
            {
                if (action->text() != text) continue;
                const auto actions = action->menu() != nullptr ? action->menu()->actions() : QList<QAction*>{action};
                for (auto* entry : actions)
                {
                    if (entry != action && entry->text() != target) continue;
                    chosen = true;
                    entry->trigger();
                }
            }
            menu->close();
        });
        interact.start(10);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_song_tree_context_menu_requested",
                                          Q_ARG(QPoint, item->view()->visualItemRect(item).center())));
        QVERIFY(chosen);
    }

    static QStringList playing_paths(QTreeView* view)
    {
        QStringList paths;
        auto* model = view->model();
        const auto visit = [&](auto&& self, const QModelIndex& parent) -> void
        {
            for (int i = 0; i < model->rowCount(parent); ++i)
            {
                const auto index = model->index(i, 0, parent);
                if (index.data(kPlayingRole).toBool()) paths.append(index.data(Qt::UserRole).toString());
                self(self, index);
            }
        };
        visit(visit, {});
        return paths;
    }

    static QStringList playlist_paths(const playlist_manager* manager, qint64 id)
    {
        QStringList paths;
        for (const auto& song : manager->get_playlist_by_id(id).songs) paths.append(song.file_path);
        return paths;
    }

    static int unscanned_songs()
    {
        QSqlQuery query("SELECT COUNT(*) FROM Songs WHERE title IS NULL");
        return query.next() ? query.value(0).toInt() : -1;
    }

    // 旧版播放列表文件和数据库所在的目录。
    static QString data_file(const QString& name)
    {
        const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(directory);
        return directory + "/" + name;
    }

    static void write_file(const QString& path, const QByteArray& content)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(content), content.size());
    }

    static QByteArray read_file(const QString& path)
    {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    // 各歌单名称及其中歌曲的文件名。
    static QList<QStringList> playlist_contents(const playlist_manager& manager)
    {
        QList<QStringList> contents;
        for (const auto& summary : manager.get_all_playlists())
        {
            QStringList entry{summary.name};
            for (const auto& song : manager.get_playlist_by_id(summary.id).songs) entry.append(song.file_name);
            contents.append(entry);
        }
        return contents;
    }

    static void save_playback_settings(const QString& file_path)
    {
        app_settings settings;
        settings.setValue("playback/filePath", file_path);
        settings.setValue("playback/positionMs", 5000);
        settings.setValue("playback/durationMs", 12000);
        settings.setValue("playback/mode", 2);
    }

    static void compare_playback_settings(const QString& file_path)
    {
        app_settings settings;
        QTRY_COMPARE(settings.value("playback/filePath").toString(), file_path);
        QCOMPARE(settings.value("playback/positionMs").toInt(), 5000);
        QCOMPARE(settings.value("playback/durationMs").toInt(), 12000);
        QCOMPARE(settings.value("playback/mode").toInt(), 2);
    }

    // 没有打开的管理器时直接修改数据库文件。
    static void run_on_database(const QString& sql)
    {
        {
            QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "external");
            db.setDatabaseName(data_file("music_library.db"));
            QVERIFY(db.open());
            QSqlQuery query(db);
            QVERIFY2(query.exec(sql), qPrintable(sql));
        }
        QSqlDatabase::removeDatabase("external");
    }

private slots:
    void init()
    {
        const QString test_scope = QStringLiteral("MusicPlayerTests-%1-%2-%3")
            .arg(QFileInfo(temp_.path()).fileName(), QString::fromLatin1(QTest::currentTestFunction()),
                 QString::fromLatin1(QTest::currentDataTag()));
        QCoreApplication::setOrganizationName(QStringLiteral("MusicPlayerTests"));
        QCoreApplication::setApplicationName(test_scope);
    }

    void cleanup()
    {
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
    }

    void initTestCase()
    {
        spdlog::set_level(spdlog::level::warn);
        QVERIFY(temp_.isValid());
        qputenv("XDG_DATA_HOME", temp_.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", temp_.path().toUtf8());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp_.path());
        QCOMPARE(app_settings().format(), QSettings::IniFormat);
        QVERIFY(app_settings().fileName().startsWith(temp_.path() + '/'));
        tone_ = temp_.filePath("tone.wav");
        encode({"-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=12", tone_});
    }

    void recording_analysis()
    {
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        auto* analysis = manager.analysis();
        const auto first = manager.get_all_playlists().first().id;
        QVERIFY(manager.create_new_playlist("测试"));
        const auto second = manager.get_all_playlists().last().id;
        const QString copy = temp_.filePath("副本.wav");
        QVERIFY(QFile::copy(tone_, copy));
        QVERIFY(manager.add_songs_to_playlist(first, {copy, tone_}));
        QVERIFY(manager.add_songs_to_playlist(second, {copy}));
        manager.increment_play_count(copy);
        manager.increment_play_count(tone_);
        QSignalSpy finished(analysis, &library_analysis::finished);
        QSignalSpy changed(analysis, &library_analysis::measurements_changed);
        analysis->start(true);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
        QStringList measured;
        for (const auto& batch : std::as_const(changed)) measured += batch.first().toStringList();
        QProcess muxers;
        muxers.start(QStandardPaths::findExecutable("ffmpeg"), {"-hide_banner", "-muxers"});
        QVERIFY(muxers.waitForFinished(5000));
        QCOMPARE(muxers.exitCode(), 0);
        const auto formats = muxers.readAllStandardOutput();
        QVERIFY(formats.contains("wav"));
        if (!formats.contains("chromaprint"))
        {
            QVERIFY(measured.isEmpty());
            QVERIFY(analysis->cache().isEmpty());
            QVERIFY(analysis->groups().isEmpty());
            QVERIFY(finished.first().at(1).toString().contains("失败 2 首"));
            QVERIFY(finished.first().at(1).toString().contains("Chromaprint"));
            QCOMPARE(manager.get_playlist_by_id(first).songs.size(), 2);
            QCOMPARE(manager.get_playlist_by_id(second).songs.size(), 1);
            return;
        }
        QCOMPARE(measured.size(), 2);
        QCOMPARE(analysis->cache().size(), 2);
        QCOMPARE(analysis->groups().size(), 1);
        QCOMPARE(analysis->groups().first().size(), 2);
        const auto& cache = analysis->cache();
        QCOMPARE(cache.value(tone_).hash, cache.value(copy).hash);
        QVERIFY(cache.value(copy).loudness < -18);
        QCOMPARE(analysis->gain(copy), 1.F);
        analysis->set_mode(normalization::track);
        QVERIFY(analysis->gain(copy) > 1.F);
        analysis->set_mode(normalization::off);
        QCOMPARE(analysis->gain(copy), 1.F);
        QVERIFY(!analysis->merge(copy, copy));
        manager.queue_play_count(copy);
        QVERIFY(analysis->merge(tone_, copy));
        for (const auto list : {first, second})
        {
            const auto songs = manager.get_playlist_by_id(list).songs;
            QCOMPARE(songs.size(), 1);
            QCOMPARE(songs.first().file_path, tone_);
        }
        QSqlQuery q("SELECT play_count, (SELECT COUNT(*) FROM Measurements) FROM Songs");
        QVERIFY(q.next());
        QCOMPARE(q.value(0).toInt(), 3);
        QCOMPARE(q.value(1).toInt(), 1);
        QVERIFY(QFileInfo::exists(copy));
        QVERIFY(QFileInfo::exists(tone_));
        q.finish();

        finished.clear();
        analysis->start(true);
        analysis->cancel();
        analysis->start(false);
        analysis->set_mode(normalization::album);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 5000);
        QVERIFY(!finished.first().first().toBool());
        QCOMPARE(analysis->cache().size(), 1);
        QVERIFY(analysis->cache().value(tone_).fingerprint.isEmpty());
        QVERIFY(analysis->cache().value(tone_).hash.isEmpty());
        QVERIFY(analysis->gain(tone_) > 1.F);
        analysis->start(true);
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 2, 5000);
        QVERIFY(!analysis->cache().value(tone_).hash.isEmpty());
    }

    void recording_gain_and_matching()
    {
        recording_info a;
        a.bytes = QFileInfo(tone_).size();
        a.modified = QFileInfo(tone_).lastModified().toMSecsSinceEpoch();
        a.loudness = -10;
        a.peak = 0;
        a.hash = "first";
        recording_info b = a;
        b.loudness = -30;
        b.peak = -2;
        b.hash = "second";
        const QString copy = temp_.filePath("same-album.wav");
        QVERIFY(QFile::copy(tone_, copy));
        b.modified = QFileInfo(copy).lastModified().toMSecsSinceEpoch();
        for (quint32 i = 0; i < 1024; ++i)
        {
            const quint32 x = i * 2654435761U;
            const quint32 y = x ^ 3U;
            a.fingerprint.append(reinterpret_cast<const char*>(&x), 4);
            b.fingerprint.append(reinterpret_cast<const char*>(&y), 4);
        }
        b.fingerprint.prepend(QByteArray(44, 0));
        recording_cache cache{{tone_, a}, {copy, b}};
        QCOMPARE(match_recordings(cache).size(), 1);
        cache[copy].fingerprint.replace(300, 1400, QByteArray(1400, 0));
        QVERIFY(match_recordings(cache).isEmpty());
        cache[copy].hash = a.hash;
        cache[copy].peak = -80;
        QCOMPARE(match_recordings(cache).size(), 1);
        cache[copy].hash = b.hash;
        QVERIFY(match_recordings(cache).isEmpty());
        normalization_index index;
        index.add(tone_, "专辑", 1000, a);
        index.add(copy, "专辑", 1000, b);
        QVERIFY(qAbs(index.gain(normalization::track, copy) - 1.12202F) < 0.0001F);
        const auto gain = index.gain(normalization::album, copy);
        QVERIFY(gain < 1.F);
        QCOMPARE(gain, index.gain(normalization::album, tone_));
        QVERIFY(index.affects(normalization::album, tone_, copy));
        QVERIFY(!index.affects(normalization::track, tone_, copy));
        index.add(copy + "/other", "专辑", 20000, b);
        QCOMPARE(gain, index.gain(normalization::album, tone_));
        QVERIFY(!index.affects(normalization::album, tone_, copy + "/other"));
        index.remove(tone_);
        QCOMPARE(index.gain(normalization::album, copy), index.gain(normalization::track, copy));
        ++b.bytes;
        index.add(copy, "专辑", 1000, b);
        QCOMPARE(index.gain(normalization::track, copy), 1.F);
    }

    void database_connection_lifecycle()
    {
        QVERIFY(!QSqlDatabase::contains());
        const auto connections = QSqlDatabase::connectionNames();
        {
            database_manager manager;
            QVERIFY(manager.initialize());
            QVERIFY(QSqlDatabase::contains());
            QVERIFY(manager.add_songs_to_library({tone_}));
            manager.queue_play_count(tone_);
            QList<qint64> affected;
            QVERIFY(manager.delete_songs({tone_}, affected));
            // 旧文件的点播不能记到同路径的新文件上。
            QVERIFY(manager.add_songs_to_library({tone_}));
            manager.queue_play_count(tone_);
        }
        QCOMPARE(QSqlDatabase::connectionNames(), connections);
        database_manager reopened;
        QVERIFY(reopened.initialize());
        QSqlQuery counts("SELECT play_count FROM Songs");
        QVERIFY(counts.next());
        QCOMPARE(counts.value(0).toInt(), 1);
        QVERIFY(!counts.next());
    }

    void lyrics_parse_tags()
    {
        const auto lines = lyrics_parser::parse("[ti:标题]\n[1:02.50]一位分钟\n[100:00.00]三位分钟\n[00:03]无小数");
        QCOMPARE(lines.size(), 3);
        QCOMPARE(lines[0].timestamp_ms, qint64{3000});
        QCOMPARE(lines[1].timestamp_ms, qint64{62500});
        QCOMPARE(lines[1].text, QString("一位分钟"));
        QCOMPARE(lines[2].timestamp_ms, qint64{6000000});

        // offset 为正表示歌词提前显示。
        const auto earlier = lyrics_parser::parse("[offset:+500]\n[00:01.00]提前\n[00:00.20]不早于零");
        QCOMPARE(earlier.size(), 2);
        QCOMPARE(earlier[0].timestamp_ms, qint64{0});
        QCOMPARE(earlier[1].timestamp_ms, qint64{500});
        const auto later = lyrics_parser::parse("[00:01.00]推后\n[offset:-250]");
        QCOMPARE(later.first().timestamp_ms, qint64{1250});
    }

    void lyrics_time_properties()
    {
        // 穷举常见精度和边界。offset 造成的同一时刻也要保持输入顺序。
        for (int minutes : {0, 1, 99, 100, 59999, 60000, 60001})
        for (int fraction = 0; fraction < 100; ++fraction)
        for (int offset : {-500, 0, 500, 60000})
        {
            const QString tag = QString("[%1:00.%2]").arg(minutes).arg(fraction, 2, 10, QChar('0'));
            const QString exact = QString("[%1:00:%2]").arg(minutes).arg(fraction * 10, 3, 10, QChar('0'));
            const auto lines = lyrics_parser::parse(tag + exact + "甲" + tag + "乙\r\n" +
                                                    exact + "译文\n[offset:" + QString::number(offset) + "]");
            const auto ms = qMax<qint64>(0, qMin(minutes, 60000) * 60000LL + fraction * 10 - offset);
            QCOMPARE(lines.size(), 3);
            for (const auto& line : lines) QCOMPARE(line.timestamp_ms, ms);
            QCOMPARE(lines[0].text, QString("甲乙"));
            QCOMPARE(lines[1].text, QString("甲乙"));
            QCOMPARE(lines[2].text, QString("译文"));
        }
    }

    void lyrics_bilingual_order()
    {
        constexpr int pairs = 40;
        QStringList interleaved;
        QStringList originals;
        QStringList translations;
        for (int i = 0; i < pairs; ++i)
        {
            const QString tag = QString("[00:%1.00]").arg(i, 2, 10, QChar('0'));
            originals.append(tag + QString("原文%1").arg(i));
            translations.append(tag + QString("译文%1").arg(i));
            interleaved << originals.last() << translations.last();
        }

        const auto misordered = [](const QStringList& source)
        {
            const auto lines = lyrics_parser::parse(source.join('\n'));
            QStringList wrong;
            for (int i = 0; i < pairs; ++i)
            {
                if (lines.value(2 * i).text != QString("原文%1").arg(i) || lines.value(2 * i + 1).text != QString("译文%1").arg(i))
                {
                    wrong.append(QString::number(i));
                }
            }
            return wrong;
        };
        const QStringList interleaved_wrong = misordered(interleaved);
        const QStringList grouped_wrong = misordered(originals + translations);
        QVERIFY2(interleaved_wrong.isEmpty() && grouped_wrong.isEmpty(),
                 qPrintable(QString("逐行交错错 %1 组：%2；先原文后译文错 %3 组：%4")
                                .arg(interleaved_wrong.size())
                                .arg(interleaved_wrong.join(','))
                                .arg(grouped_wrong.size())
                                .arg(grouped_wrong.join(','))));
    }

    void lyrics_character_timing()
    {
        const auto repeated = lyrics_parser::parse("[00:01][00:05]<00:01.20>甲[00:01.60]乙<00:02.00>\n[offset:+100]");
        QCOMPARE(repeated.size(), 2);
        for (int i = 0; i < 2; ++i)
        {
            const auto points = lyrics_parser::highlights(repeated[i], 7000);
            QCOMPARE(points.size(), 2);
            QCOMPARE(points[0].ms, 1100 + i * 4000);
            QCOMPARE(points[1].ms, 1500 + i * 4000);
            QCOMPARE(points[1].offset, 2);
        }
        const auto early = lyrics_parser::parse("[offset:+500]\n[00:00]甲<00:01>乙");
        const auto clipped = lyrics_parser::highlights(early.first(), 2000);
        QCOMPARE(clipped.size(), 2);
        QCOMPARE(clipped[0].ms, 0);
        QCOMPARE(clipped[1].ms, 500);

        const auto plain = lyrics_parser::highlights({0, QStringLiteral("e\u0301 👩‍💻 字")}, 900);
        QCOMPARE(plain.size(), 3);
        QCOMPARE(plain[0].offset, 2);
        QCOMPARE(plain[1].offset, 8);
        QCOMPARE(plain[2].ms, 600);
    }

    void lyrics_inline_time_tags()
    {
        const auto parse = [](const QString& text)
        {
            QStringList result;
            for (const auto& line : lyrics_parser::parse(text)) result.append(QString("%1 %2").arg(line.timestamp_ms).arg(line.text));
            return result;
        };
        QCOMPARE(parse("[00:01.00]你[00:01.50]好[00:02.00]\n[00:03.00]Hello [00:03.50]world"), QStringList({"1000 你好", "3000 Hello world"}));
        // 开头连续的标签表示整行重复。
        QCOMPARE(parse("[00:01.00][00:05.00]重复"), QStringList({"1000 重复", "5000 重复"}));
        QCOMPARE(parse("[00:01.00] [00:05.00]重复"), QStringList({"1000 重复", "5000 重复"}));
        QCOMPARE(parse("[00:01.00][00:05.00]你[00:01.50]好[00:02.00]"), QStringList({"1000 你好", "5000 你好"}));
        QCOMPARE(parse("[00:01.00][00:02.00]"), QStringList({"1000 ", "2000 "}));

        const QStringList expected{"500 第一句", "1500 第二句"};
        for (const QString newline : {"\r", "\r\n", "\n"})
        {
            QCOMPARE(parse(QStringList({"[offset:500]", "[00:01.00]第一句", "[00:02.00]第二句"}).join(newline)), expected);
        }
    }

    void lyrics_time_limits()
    {
        const auto order = [](const QString& text)
        {
            QStringList result;
            for (const auto& line : lyrics_parser::parse(text)) result.append(line.text);
            return result;
        };
        // 分别为乘法溢出和超出 64 位整数，都应排在正常歌词之后。
        for (const QString minutes : {"153722867280913", "99999999999999999999999"})
        {
            QCOMPARE(order("[" + minutes + ":00]过大\n[00:01.00]正常"), QStringList({"正常", "过大"}));
        }
        for (const QString offset : {"-9223372036854775808", "-99999999999999999999999"})
        {
            const auto lines = lyrics_parser::parse("[offset:" + offset + "]\n[00:01.00]推后");
            QCOMPARE(lines.size(), 1);
            QVERIFY(lines.first().timestamp_ms > 1000);
        }
        for (const QString offset : {"9223372036854775807", "99999999999999999999999"})
        {
            const auto lines = lyrics_parser::parse("[offset:" + offset + "]\n[00:01.00]提前");
            QCOMPARE(lines.size(), 1);
            QCOMPARE(lines.first().timestamp_ms, qint64{0});
        }
    }

    void gb18030_text()
    {
        // 正文含四字节字符，或以 GB18030 的 BOM 开头。
        QCOMPARE(decode_text_file("\xB5\xDA\xB6\xFE\xBE\xE4\x81\x39\xEF\x31"), QString("第二句㐂"));
        QCOMPARE(decode_text_file("\x84\x31\x95\x33[00:01.00]\xB5\xDA\xD2\xBB\xBE\xE4"), QString("[00:01.00]第一句"));
        QCOMPARE(decode_tag_text("\xB5\xDA\xB6\xFE\xBE\xE4\x81\x39\xEF\x31", "mp3"), QString("第二句㐂"));
        // GBK 用单字节 0x80 表示欧元符号，GB18030 没有这种写法。
        QCOMPARE(decode_text_file("\xBC\xDB\xB8\xF1\x80""5"), QString("价格€5"));
        QCOMPARE(decode_text_file("\x81\x80\x80"), QString("亐€"));
        QCOMPARE(decode_text_file("\x81\x39\xEF\x31\x80"), QString("㐂€"));

        // 重音字母、符号与数字交错时也能按四字节解码，但仍是西文。
        for (const char* text : {"É1È2", "É1È2É3È4", "°1°2°3°4", "Ré1é2"})
        {
            QCOMPARE(decode_tag_text(QString(text).toLatin1(), "mp3"), QString(text));
            QCOMPARE(decode_tag_text(text, "mp3"), QString(text));
        }
    }

    void decomposed_tags()
    {
        QCOMPARE(decode_tag_text("Bjo\u0308rk", "mp3"), QString("Björk"));
        QCOMPARE(decode_tag_text("E\u0301lan", "flac"), QString("Élan"));
    }

    void decomposed_song_text()
    {
        const Song song{"/music/E\u0301lan.mp3", "E\u0301lan.mp3", 1000, {}, "Bjo\u0308rk", {}};
        const song_text_fields fields(song);
        QCOMPARE(song_display_title(song), QString("Élan"));
        QCOMPARE(song_display_artist(song), QString("Björk"));
        QCOMPARE(fields.search_text(), QString("Élan.mp3\n\nBjörk"));
        const auto stored = fields.unpack(song.file_path, song.duration_ms);
        QCOMPARE(stored.file_name, song.file_name);
        QCOMPARE(stored.file_path, song.file_path);
        QCOMPARE(stored.artist, song.artist);
    }

    void tag_trailing_high_byte()
    {
        QCOMPARE(decode_tag_text("\xFF", "mp3"), QString("ÿ"));
        QCOMPARE(decode_tag_text("L'Ha\xFF", "mp3"), QString("L'Haÿ"));
    }

    void id3v1_truncated_title()
    {
        // ID3v1 每项 30 字节，“会”只剩前半个字节；ID3v2 中的副本由 FFmpeg 按 Latin-1 转成了 UTF-8。
        const QByteArray cut("A\xB2\xE2\xCA\xD4\xB8\xE8\xC7\xFA\xC3\xFB\xB3\xC6\xB1\xC8\xBD\xCF\xB3\xA4\xB5\xC4\xC7\xE9\xBF\xF6\xCF\xC2\xBB\xE1\xBD");
        QCOMPARE(cut.size(), 30);
        QCOMPARE(decode_tag_text(cut, "mp3"), QString("A测试歌曲名称比较长的情况下会"));
        QCOMPARE(decode_tag_text(QString::fromLatin1(cut).toUtf8(), "mp3"), QString("A测试歌曲名称比较长的情况下会"));
        for (const char* text : {"Une chanson pour un autre café", "La journée créée au grand café", "Canção de amor até amanhã é ré"})
        {
            const QByteArray latin = QString(text).toLatin1();
            QCOMPARE(latin.size(), 30);
            QCOMPARE(decode_tag_text(latin, "mp3"), QString(text));
            QCOMPARE(decode_tag_text(text, "mp3"), QString(text));
        }
    }

    void incomplete_utf8_tail()
    {
        // 末尾像未完成 UTF-8 序列的单个汉字和西文。
        QCOMPARE(decode_tag_text("\xE1\xB0", "mp3"), QString("岚"));
        QCOMPARE(decode_tag_text("Live \xE1\xB0", "mp3"), QString("Live 岚"));
        QCOMPARE(decode_tag_text("Caf\xE9", "mp3"), QString("Café"));
        QCOMPARE(decode_text_file("[00:01.00]\xE1\xB0"), QString("[00:01.00]岚"));

        // 截断的 UTF-8 只丢掉不完整的末字。
        QCOMPARE(decode_tag_text(QByteArray("A测试歌曲名称比较长").left(27), "mp3"), QString("A测试歌曲名称比较"));
        QCOMPARE(decode_tag_text(QByteArray("A测试歌曲名称比较长的").left(30), "mp3"), QString("A测试歌曲名称比较长"));
        QCOMPARE(decode_tag_text(QByteArray("Björk é").left(8), "mp3"), QString("Björk "));
        QCOMPARE(decode_tag_text(QByteArray("A long English title before 你好").left(30), "mp3"), QString("A long English title before "));
        QCOMPARE(decode_text_file(QByteArray("[00:01.00]你好").left(15)), QString("[00:01.00]你"));
    }

    static void accept_question_boxes(QTimer& timer, QObject* context)
    {
        connect(&timer, &QTimer::timeout, context, []
        {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
            {
                if (auto* yes = box->button(QMessageBox::Yes)) yes->click();
                else box->accept();
            }
        });
        timer.start(10);
    }

    void folder_scope()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto first = temp.filePath("A");
        const auto sibling = temp.filePath("B");
        QVERIFY(QDir().mkdir(first));
        QVERIFY(QDir().mkdir(sibling));
        const auto a = first + "/a.wav";
        const auto b = sibling + "/b.wav";
        const auto extra = first + "/new.wav";
        const auto renamed = sibling + "/moved.wav";
        QVERIFY(QFile::copy(tone_, a));
        QVERIFY(QFile::copy(tone_, b));
        database_manager db;
        QVERIFY(db.initialize());
        QVERIFY(db.add_songs_to_library({a, b}));
        const auto id = playlist_catalog::song_id(a);
        QVERIFY(id);
        int changes = 0;
        {
            folder_sync initial(&db, this);
            connect(&initial, &folder_sync::synchronized, this, [&] { ++changes; });
            initial.request(true);
            QTRY_COMPARE(changes, 1);
        }
        QVERIFY(QFile::remove(b));
        QVERIFY(QFile::copy(tone_, extra));
        folder_sync sync(&db, this);
        connect(&sync, &folder_sync::synchronized, this, [&] { ++changes; });
        sync.added({a});
        QTRY_COMPARE(changes, 2);
        QVERIFY(playlist_catalog::song_id(extra));
        QVERIFY(playlist_catalog::song_id(b));
        sync.request(true);
        QTRY_COMPARE(changes, 3);
        QVERIFY(!playlist_catalog::song_id(b));
        QVERIFY(QFile::rename(a, renamed));
        QTRY_COMPARE_WITH_TIMEOUT(playlist_catalog::song_id(renamed).value_or(-1), *id, 4000);
        QVERIFY(!playlist_catalog::song_id(a));
    }

    void folder_refresh()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto before = dir.filePath("原名.wav");
        const auto after = dir.filePath("新名.wav");
        const auto other = dir.filePath("同目录.wav");
        const auto added = dir.filePath("新增.WAV");
        QVERIFY(QFile::copy(tone_, before));
        QVERIFY(QFile::copy(tone_, other));
        qint64 list;
        {
            playlist_window window;
            window.show();
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            auto* manager = window.findChild<playlist_manager*>();
            list = manager->get_all_playlists().first().id;
            QVERIFY(manager->add_songs_to_playlist(list, {before}));
            manager->queue_play_count(before);
            QSignalSpy refreshed(manager, &playlist_manager::refresh_finished);
            QTest::keyClick(&window, Qt::Key_F5);
            QTRY_COMPARE(refreshed.size(), 1);
            QCOMPARE(manager->get_library_songs().size(), 1);
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            auto* branch = tree->topLevelItem(0);
            tree->setCurrentItem(branch->child(0));
            QVERIFY(branch->child(0)->isSelected());
            const auto original_id = manager->tracks()->id_for_path(before);
            QVERIFY(original_id);
            QMap<QString, QString> renamed;
            QList<track_id> created;
            connect(manager, &playlist_manager::library_updated, &window, [&](const library_changes& update)
            {
                renamed.insert(update.renamed);
                created.append(update.added);
            });
            QVERIFY(QFile::rename(before, after));
            QVERIFY(QFile::copy(tone_, added));
            QTRY_COMPARE_WITH_TIMEOUT(manager->get_library_songs().size(), 2, 4000);
            QCOMPARE(renamed.value(before), after);
            QVERIFY(!manager->tracks()->id_for_path(before));
            QVERIFY(manager->tracks()->id_for_path(after) == original_id);
            QCOMPARE(created.size(), 1);
            QVERIFY(manager->tracks()->id_for_path(added) == created.first());
            const auto songs = manager->get_playlist_by_id(list).songs;
            QCOMPARE(songs.size(), 1);
            QCOMPARE(songs.first().file_path, after);
            QCOMPARE(tree->currentItem(), branch->child(0));
            QVERIFY(tree->currentItem()->isSelected());
            QCOMPARE(tree->currentItem()->data(0, Qt::UserRole).toString(), after);
            QSqlQuery counts("SELECT file_path FROM Songs WHERE play_count=1");
            QVERIFY(counts.next());
            QCOMPARE(counts.value(0).toString(), after);
            counts.finish();
            QVERIFY(manager->delete_songs_from_library({added}));
            manager->refresh_folders();
            QTRY_COMPARE(refreshed.size(), 2);
            QCOMPARE(manager->get_library_songs().size(), 1);
        }
        QVERIFY(QFile::rename(after, before));
        {
            playlist_manager manager;
            QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
            QSignalSpy renamed(&manager, &playlist_manager::paths_changed);
            QTRY_COMPARE_WITH_TIMEOUT(renamed.size(), 1, 4000);
            QCOMPARE(manager.get_playlist_by_id(list).songs.first().file_path, before);
            QVERIFY(QFile::remove(before));
            QTRY_VERIFY_WITH_TIMEOUT(manager.get_library_songs().isEmpty(), 4000);
            QVERIFY(manager.get_playlist_by_id(list).songs.isEmpty());
            QVERIFY(QFileInfo::exists(added));
        }
    }

    void renamed_restore_removed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto before = dir.filePath("原名.wav");
        const auto after = dir.filePath("新名.wav");
        QVERIFY(QFile::copy(tone_, before));
        qint64 list;
        {
            playlist_manager manager;
            QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
            list = manager.get_all_playlists().first().id;
            QVERIFY(manager.add_songs_to_playlist(list, {before}));
            QSignalSpy refreshed(&manager, &playlist_manager::refresh_finished);
            manager.refresh_folders();
            QTRY_COMPARE(refreshed.size(), 1);
        }
        save_playback_settings(before);
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        QSignalSpy refreshed(manager, &playlist_manager::refresh_finished);
        manager->refresh_folders();
        QTRY_COMPARE(refreshed.size(), 1);
        compare_playback_settings(before);
        QVERIFY(QTest::qWaitFor([&] { return QFile::rename(before, after); }, 3000));
        manager->refresh_folders();
        QTRY_COMPARE(refreshed.size(), 2);
        const auto songs = manager->get_playlist_by_id(list).songs;
        QCOMPARE(songs.size(), 1);
        QCOMPARE(songs.first().file_path, after);
        compare_playback_settings(after);
        QVERIFY(manager->remove_songs_from_playlist(list, {0}));
        QTRY_VERIFY(!app_settings().contains("playback/filePath"));
    }

    void nested_folder_watch()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        manager.watch_folder(dir.path());
        QSignalSpy refreshed(&manager, &playlist_manager::refresh_finished);
        manager.refresh_folders();
        QTRY_COMPARE(refreshed.size(), 1);
        QVERIFY(QDir().mkpath(dir.filePath("Disc1")));
        const auto file = dir.filePath("Disc1/歌曲.wav");
        QVERIFY(QFile::copy(tone_, file));
        QTRY_COMPARE_WITH_TIMEOUT(manager.get_library_songs().size(), 1, 4000);
        QCOMPARE(manager.get_library_songs().first().song.file_path, QFileInfo(file).canonicalFilePath());
    }

    void folder_offline()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto root = dir.filePath("专辑");
        const auto offline = dir.filePath("离线");
        QVERIFY(QDir().mkpath(root));
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        manager.watch_folder(root);
        QSignalSpy refreshed(&manager, &playlist_manager::refresh_finished);
        manager.refresh_folders();
        QTRY_COMPARE(refreshed.size(), 1);
        QVERIFY(QFile::copy(tone_, root + "/歌曲.wav"));
        QTRY_COMPARE_WITH_TIMEOUT(manager.get_library_songs().size(), 1, 4000);
        music_library_view view(&manager);
        view.show();
        auto* model = static_cast<music_library_model*>(view.model());
        const auto path = QFileInfo(root + "/歌曲.wav").canonicalFilePath();
        QVERIFY(!path.isEmpty());
        QCOMPARE(manager.get_library_songs().first().song.file_path, path);
        QTRY_VERIFY_WITH_TIMEOUT(model->find_song(path).isValid(), 3000);
        QTRY_VERIFY(model->find_song(path).data(Qt::ToolTipRole).toString().contains(path));
        QTRY_VERIFY(model->find_song(path).siblingAtColumn(1).data().toString() != "失效");
        view.setCurrentIndex(model->find_song(path));
        const QPersistentModelIndex song(view.currentIndex());
        QVERIFY(QTest::qWaitFor([&] { return QDir().rename(root, offline); }, 3000));
        manager.refresh_folders();
        QTRY_COMPARE(refreshed.size(), 2);
        QVERIFY(refreshed.last().first().toString().contains("1 首暂不可用"));
        QVERIFY(song.isValid());
        QCOMPARE(view.currentIndex(), song);
        QCOMPARE(view.currentIndex().siblingAtColumn(1).data().toString(), QString("失效"));
        QCOMPARE(manager.get_library_songs().size(), 1);

        QSqlQuery query;
        QVERIFY(query.exec("ALTER TABLE FolderState RENAME TO MissingState"));
        manager.refresh_folders();
        QTRY_COMPARE(refreshed.size(), 3);
        QCOMPARE(refreshed.last().first().toString(), QString("音乐库刷新失败，请稍后重试"));
        QVERIFY(query.exec("ALTER TABLE MissingState RENAME TO FolderState"));
        manager.refresh_folders();
        QTRY_COMPARE(refreshed.size(), 4);
        QVERIFY(refreshed.last().first().toString().contains("1 首暂不可用"));
        QVERIFY(song.isValid());
        QCOMPARE(view.currentIndex(), song);
        QCOMPARE(view.currentIndex().siblingAtColumn(1).data().toString(), QString("失效"));
        QCOMPARE(manager.get_library_songs().size(), 1);
    }

    void library_store()
    {
        playlist_manager manager;
        manager.initialize_and_load();
        const qint64 first = manager.get_all_playlists().first().id;
        QVERIFY(manager.create_new_playlist("目标"));
        const qint64 target = manager.get_all_playlists().last().id;
        const QString a = temp_.filePath("library-a.wav");
        const QString b = temp_.filePath("library-b.wav");
        const QString c = temp_.filePath("library-c.wav");
        QList<library_changes> updates;
        connect(&manager, &playlist_manager::library_updated, &manager,
                [&](const library_changes& changes) { updates.append(changes); });
        QVERIFY(manager.add_songs_to_playlist(first, {a, b}));
        QCOMPARE(updates.size(), 1);
        QCOMPARE(updates.last().added.size(), 2);
        QVERIFY(updates.last().memberships);
        QVERIFY(manager.tracks()->id_for_path(a) == updates.last().added.first());
        QVERIFY(manager.add_songs_to_playlist(target, {b}));
        QCOMPARE(updates.size(), 2);
        QVERIFY(updates.last().added.isEmpty());
        QVERIFY(updates.last().memberships && !updates.last().reset);
        const auto find = [&](const QString& path)
        {
            for (const auto& entry : manager.get_library_songs())
            {
                if (entry.song.file_path == path) return entry;
            }
            return LibrarySong{};
        };

        // 从歌单移除不影响音乐库。
        QVERIFY(manager.remove_songs_from_playlist(first, {0}));
        QCOMPARE(find(a).song.file_path, a);
        QVERIFY(find(a).playlists.isEmpty());
        QStringList b_lists = find(b).playlists;
        b_lists.sort();
        QStringList expected{"默认列表", "目标"};
        expected.sort();
        QCOMPARE(b_lists, expected);

        QSignalSpy library_changed(&manager, &playlist_manager::library_changed);
        QVERIFY(manager.add_songs_to_library({c, a, c}));
        QCOMPARE(updates.last().added, QList<track_id>{find(c).id});
        QVERIFY(!updates.last().memberships);
        QCOMPARE(manager.get_library_songs().size(), 3);
        QVERIFY(find(c).playlists.isEmpty());
        QCOMPARE(library_changed.count(), 1);

        QSignalSpy changed(&manager, &playlist_manager::songs_changed_in_playlist);
        const auto removed = manager.tracks()->id_for_path(b);
        QVERIFY(removed);
        QVERIFY(manager.delete_songs_from_library({b}));
        QCOMPARE(updates.last().removed, QStringList{b});
        QVERIFY(!manager.tracks()->id_for_path(b));
        QCOMPARE(manager.get_library_songs().size(), 2);
        QVERIFY(manager.get_playlist_by_id(first).songs.isEmpty());
        QVERIFY(manager.get_playlist_by_id(target).songs.isEmpty());
        QList<qint64> changed_ids;
        for (const auto& args : changed) changed_ids.append(args.first().toLongLong());
        std::sort(changed_ids.begin(), changed_ids.end());
        QCOMPARE(changed_ids, QList<qint64>({first, target}));
        QCOMPARE(library_changed.count(), 2);
        QVERIFY(manager.add_songs_to_library({b}));
        QVERIFY(manager.tracks()->id_for_path(b) != removed);
        QCOMPARE(updates.last().added, QList<track_id>{find(b).id});
    }

    static QModelIndexList library_rows(const music_library_view* view)
    {
        auto* model = view->model();
        QModelIndexList rows;
        for (int i = 0; i < model->rowCount(); ++i)
        {
            const auto item = model->index(i, 0);
            if (!model->hasChildren(item)) rows.append(item);
            for (int j = 0; j < model->rowCount(item); ++j) rows.append(model->index(j, 0, item));
        }
        return rows;
    }

    void library_page()
    {
        playlist_window window;
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 first = manager->get_all_playlists().first().id;
        QVERIFY(manager->create_new_playlist("目标"));
        const qint64 target = manager->get_all_playlists().last().id;
        const QString extra = temp_.filePath("library-extra.wav");
        QVERIFY(QFile::copy(tone_, extra));
        const QString missing = temp_.filePath("library-missing.wav");
        QVERIFY(manager->add_songs_to_playlist(first, {tone_, missing}));
        QVERIFY(manager->add_songs_to_library({extra}));

        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* view = window.findChild<music_library_view*>("musicLibraryView");
        QVERIFY(view != nullptr);
        QVERIFY(!view->isVisible());
        window.findChild<QPushButton*>("libraryTabButton")->click();
        QVERIFY(view->isVisible());
        QVERIFY(!tree->isVisible());
        const auto row_paths = [&]
        {
            QStringList paths;
            for (int i = 0; i < view->model()->rowCount(); ++i)
            {
                paths.append(view->model()->index(i, 0).data(Qt::UserRole).toString());
            }
            return paths;
        };
        QCOMPARE(row_paths(), QStringList({extra, missing, tone_}));
        const auto select = [&](const QString& path)
        {
            view->clearSelection();
            for (int i = 0; i < view->model()->rowCount(); ++i)
            {
                const auto item = view->model()->index(i, 0);
                if (item.data(Qt::UserRole).toString() == path)
                {
                    view->setCurrentIndex(item);
                }
            }
        };

        select(extra);
        const QPersistentModelIndex selected(view->currentIndex());
        QVERIFY(QMetaObject::invokeMethod(view, "add_selected_to_playlist", Q_ARG(qint64, target)));
        QCOMPARE(manager->get_playlist_by_id(target).songs.size(), 1);
        QCOMPARE(manager->get_playlist_by_id(target).songs.first().file_path, extra);
        QVERIFY(selected.isValid());
        QVERIFY(selected.data(Qt::ToolTipRole).toString().contains(manager->get_playlist_by_id(target).name));
        QVERIFY(manager->rename_playlist(target, "新的目标"));
        QVERIFY(selected.data(Qt::ToolTipRole).toString().contains("新的目标"));
        QVERIFY(manager->remove_songs_from_playlist(target, {0}));
        QVERIFY(selected.data(Qt::ToolTipRole).toString().contains("未加入歌单"));
        QVERIFY(manager->add_songs_to_playlist(target, {extra}));
        QCOMPARE(selected.data(Qt::UserRole).toString(), extra);
        QVERIFY(selected.data(Qt::ToolTipRole).toString().contains("新的目标"));

        QTest::keyClick(&window, Qt::Key_F, Qt::ControlModifier);
        QTest::keyClicks(window.findChild<QLineEdit*>("songSearchEdit"), "extra");
        QCOMPARE(row_paths(), QStringList({extra}));
        QTest::keyClick(window.findChild<QLineEdit*>("songSearchEdit"), Qt::Key_Escape);
        QCOMPARE(row_paths().size(), 3);

        // 从音乐库移除会同时移出所有歌单。
        select(missing);
        view->set_filter("extra");
        QVERIFY(view->selectionModel()->selectedRows().isEmpty());
        view->set_filter({});
        QCOMPARE(view->currentIndex().data(Qt::UserRole).toString(), missing);
        QCOMPARE(view->selectionModel()->selectedRows().size(), 1);
        view->set_filter("extra");
        select(extra);
        view->set_filter({});
        QCOMPARE(view->selectionModel()->selectedRows().size(), 1);
        QCOMPARE(view->selectionModel()->selectedRows().first().data(Qt::UserRole).toString(), extra);
        select(missing);
        view->setFocus();
        QTimer confirm;
        accept_question_boxes(confirm, &window);
        QTest::keyClick(view, Qt::Key_Delete);
        confirm.stop();
        QCOMPARE(row_paths(), QStringList({extra, tone_}));
        QCOMPARE(manager->get_playlist_by_id(first).songs.size(), 1);
        QCOMPARE(tree->topLevelItem(0)->childCount(), 1);

        const QString gone = temp_.filePath("library-gone.wav");
        QVERIFY(manager->add_songs_to_library({gone}));
        QTRY_COMPARE(row_paths().size(), 3);
        QTimer confirm_cleanup;
        accept_question_boxes(confirm_cleanup, &window);
        QVERIFY(QMetaObject::invokeMethod(view, "on_cleanup_invalid_action"));
        QTRY_COMPARE(row_paths(), QStringList({extra, tone_}));
        confirm_cleanup.stop();

        auto* controller = window.findChild<playback_controller*>();
        QSignalSpy started(controller, &playback_controller::playback_started);
        for (int i = 0; i < view->model()->rowCount(); ++i)
        {
            const auto item = view->model()->index(i, 0);
            if (item.data(Qt::UserRole).toString() == tone_) emit view->doubleClicked(item);
        }
        QCOMPARE(started.count(), 1);
        QCOMPARE(started.last().first().toString(), tone_);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));

        window.findChild<QPushButton*>("playlistTabButton")->click();
        QVERIFY(tree->isVisible());
        QVERIFY(!view->isVisible());
    }

    void large_library()
    {
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        QSqlQuery q;
        QVERIFY(q.exec("WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<4100) "
                       "INSERT INTO Songs(song_id,file_path,file_name,title,artist,album,duration_ms) "
                       "SELECT i,'/test/'||i,i||'.wav','音乐 '||i,'歌手','专辑 '||(i%3),36000000 FROM ids"));
        music_library_view view(&manager);
        auto* model = static_cast<music_library_model*>(view.model());
        view.show();
        QVERIFY(model->empty());
        view.set_grouping(music_library_view::grouping::artist);
        view.set_grouping(music_library_view::grouping::album);
        QVERIFY(q.exec("DELETE FROM Songs WHERE song_id=1"));
        emit manager.library_changed();
        view.set_filter("4100.wav");
        view.focus_first_match();
        QTRY_COMPARE(view.currentIndex().data().toString(), QString("音乐 4100"));
        QCOMPARE(view.currentIndex().data(kAlbumRole).toString(), QString("专辑 2"));
        QCOMPARE(view.currentIndex().parent().data(Qt::UserRole).toString(), QString("专辑 2"));
        QCOMPARE(model->rowCount(), 1);
        QVERIFY(!view.contains_path("/test/1"));
        view.set_filter({});
        QCOMPARE(model->rowCount(), 3);
        QCOMPARE(view.song_paths().size(), 4099);
        view.collapse(model->find_song("/test/3").parent());
        emit manager.library_changed();
        emit manager.songs_scanned({{"/test/4100", {1000, "新标题", "新人", "新专辑"}}});
        QTRY_COMPARE(view.currentIndex().data().toString(), QString("新标题"));
        QCOMPARE(view.currentIndex().parent().data(Qt::UserRole).toString(), QString("新专辑"));
        QVERIFY(!view.isExpanded(model->find_song("/test/3").parent()));
        const QPersistentModelIndex unchanged(view.currentIndex());
        emit manager.songs_scanned({{"/test/4100", {3000, "新标题", "新人", "新专辑"}}});
        view.song_paths();
        QCOMPARE(unchanged, view.currentIndex());
        view.set_filter("第二批");
        emit manager.songs_scanned({{"/test/4100", {1000, "第一批", "新人", "新专辑"}}});
        emit manager.songs_scanned({{"/test/4100", {1000, "第二批", "新人", "专辑 2"}}});
        QTRY_COMPARE(model->rowCount(), 1);
        QCOMPARE(view.currentIndex().data().toString(), QString("第二批"));
        QCOMPARE(view.currentIndex().parent().data(Qt::UserRole).toString(), QString("专辑 2"));
        view.set_filter({});
        QCOMPARE(model->rowCount(), 3);
        view.set_grouping(music_library_view::grouping::none);
        QCOMPARE(view.song_paths().size(), 4099);
        QCOMPARE(model->rowCount(), 4099);
        QVERIFY(!view.currentIndex().parent().isValid());
        emit manager.library_changed();
        view.set_filter("10.wav");
        view.focus_first_match();
        view.set_filter("11.wav");
        view.song_paths();
        QVERIFY(!view.currentIndex().isValid());
        view.set_filter({});
        QCOMPARE(view.currentIndex().data(Qt::UserRole).toString(), QString("/test/4100"));
        emit manager.library_changed();
    }

    void library_grouping()
    {
        const QString a1 = temp_.filePath("group-a1.mp3");
        const QString a2 = temp_.filePath("group-a2.mp3");
        const QString b1 = temp_.filePath("group-b1.mp3");
        const QString none = temp_.filePath("group-none.wav");
        encode({"-i", tone_, "-t", "1", "-metadata", "artist=歌手甲", "-metadata", "album=专辑一", a1});
        encode({"-i", tone_, "-t", "1", "-metadata", "artist=歌手甲", "-metadata", "album=专辑二", a2});
        encode({"-i", tone_, "-t", "1", "-metadata", "artist=Beta", "-metadata", "album=专辑一", b1});
        QVERIFY(QFile::copy(tone_, none));

        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->add_songs_to_library({a1, a2, b1, none}));
        const auto scanned = []
        {
            QSqlQuery query("SELECT COUNT(*) FROM Songs WHERE title IS NULL");
            return query.next() && query.value(0).toInt() == 0;
        };
        QTRY_VERIFY_WITH_TIMEOUT(scanned(), 3000);
        window.findChild<QPushButton*>("libraryTabButton")->click();
        auto* view = window.findChild<music_library_view*>("musicLibraryView");
        QAbstractItemModelTester check(view->model(), QAbstractItemModelTester::FailureReportingMode::QtTest);
        const auto top_texts = [&]
        {
            QStringList texts;
            for (int i = 0; i < view->model()->rowCount(); ++i)
            {
                texts.append(view->model()->index(i, 0).data().toString());
            }
            return texts;
        };
        QTRY_COMPARE(top_texts(), QStringList({"group-a1", "group-a2", "group-b1", "group-none"}));

        // 没有标题标签时显示去掉扩展名的文件名；搜索同时匹配标签和完整文件名。
        view->set_filter("b1.mp3");
        QCOMPARE(top_texts(), QStringList({"group-b1"}));
        view->set_filter("歌手甲");
        QCOMPARE(top_texts(), QStringList({"group-a1", "group-a2"}));
        view->set_filter("专辑一");
        QCOMPARE(top_texts(), QStringList({"group-a1", "group-b1"}));
        view->set_filter({});

        view->set_grouping(music_library_view::grouping::artist);
        QCOMPARE(top_texts(), QStringList({"Beta [1]", "歌手甲 [2]", "未知歌手 [1]"}));
        QVERIFY(!(view->model()->index(0, 0).flags() & Qt::ItemIsSelectable));
        view->set_filter("专辑二");
        QCOMPARE(top_texts(), QStringList({"歌手甲 [2]"}));
        view->focus_first_match();
        QCOMPARE(view->currentIndex().data(Qt::UserRole).toString(), a2);
        view->set_filter({});

        // 折叠的分组在刷新后保持折叠，里面的歌曲不参与全选后的批量操作。
        const auto group = view->model()->index(1, 0);
        QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, view->visualRect(group).center());
        QVERIFY(!view->isExpanded(group));
        QVERIFY(manager->create_new_playlist("刷新"));
        QVERIFY(!view->isExpanded(view->model()->index(1, 0)));
        view->selectAll();
        const qint64 target = manager->get_all_playlists().last().id;
        view->add_selected_to_playlist(target);
        QStringList added;
        for (const auto& song : manager->get_playlist_by_id(target).songs) added.append(song.file_path);
        added.sort();
        QCOMPARE(added, QStringList({b1, none}));

        view->set_grouping(music_library_view::grouping::album);
        QCOMPARE(top_texts(), QStringList({"专辑一 [2]", "专辑二 [1]", "未知专辑 [1]"}));
        music_library_view restored(manager);
        QCOMPARE(app_settings().value("library/grouping").toString(), QString("album"));
        restored.show();
        QCOMPARE(restored.model()->index(0, 0).data().toString(), QString("专辑一 [2]"));
        view->set_grouping(music_library_view::grouping::none);
    }

    void library_bulk_import()
    {
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        const auto target = manager->get_all_playlists().first().id;
        QSqlQuery query;
        QVERIFY(query.exec("WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<320) "
                           "INSERT INTO Songs(song_id,file_path,file_name,title,artist,album,duration_ms) "
                           "SELECT i,'/test/'||i,i||'.wav','曲目 '||i,'歌手','专辑',1000 FROM ids"));
        window.findChild<QPushButton*>("libraryTabButton")->click();
        auto* view = window.findChild<music_library_view*>("musicLibraryView");
        view->set_grouping(music_library_view::grouping::none);
        const auto paths = view->song_paths();
        QCOMPARE(paths.size(), 320);
        view->selectAll();
        QSignalSpy completed(manager, &playlist_manager::add_songs_finished);
        view->add_selected_to_playlist(target);
        QVERIFY(completed.isEmpty());
        window.findChild<QPushButton*>("playlistTabButton")->click();
        QTRY_COMPARE(completed.size(), 1);
        QVERIFY(completed.first().at(1).toBool());
        QCOMPARE(completed.first().at(2).toLongLong(), paths.size());
        QStringList saved;
        for (const auto& song : manager->get_playlist_by_id(target).songs) saved.append(song.file_path);
        QCOMPARE(saved, paths);
    }

    void library_transaction_changes()
    {
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        QSqlQuery q;
        QVERIFY(q.exec("WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<2100) "
                       "INSERT INTO Songs(song_id,file_path,file_name,title,artist,album,duration_ms) "
                       "SELECT i,'/test/'||i,i||'.wav','曲目 '||i,'歌手','专辑 '||(i%3),1000 FROM ids"));
        music_library_view view(&manager);
        view.set_grouping(music_library_view::grouping::album);
        view.show();
        QCOMPARE(view.song_paths().size(), 2100);
        auto* model = static_cast<music_library_model*>(view.model());
        view.setCurrentIndex(model->find_song("/test/7"));
        QPersistentModelIndex selected(view.currentIndex());
        QVERIFY(manager.add_songs_to_playlist(manager.get_all_playlists().first().id, {"/test/7"}));
        QCOMPARE(selected, view.currentIndex());
        QVERIFY(selected.isValid());
        view.set_filter("7.wav");
        QVERIFY(q.exec("UPDATE Songs SET file_path='/moved',file_name='moved7.wav' WHERE song_id=7"));
        QVERIFY(q.exec("DELETE FROM Songs WHERE song_id IN (3,2000)"));
        QVERIFY(q.exec("INSERT INTO Songs(song_id,file_path,file_name,title,artist,album,duration_ms) "
                       "VALUES(2200,'/added','7.wav','A','B','新专辑',5000)"));
        library_changes changes;
        changes.renamed.insert("/test/7", "/moved");
        changes.removed = {"/test/3", "/test/2000"};
        changes.added = {2200};
        emit manager.library_changed(changes);
        QCOMPARE(view.currentIndex().data(Qt::UserRole).toString(), QString("/moved"));
        QCOMPARE(model->find_song("/added").parent().data(Qt::UserRole).toString(), QString("新专辑"));
        QVERIFY(!view.contains_path("/test/7"));
        QVERIFY(!view.contains_path("/test/3"));
        view.set_filter({});
        auto expected = library_catalog::read(QSqlDatabase::database().databaseName(), music_library_view::grouping::album, {});
        QVERIFY(expected);
        QCOMPARE(view.song_paths(), expected->paths());
        QCOMPARE(model->find_song("/moved").data(Qt::UserRole).toString(), QString("/moved"));
        QCOMPARE(view.currentIndex().data(Qt::UserRole).toString(), QString("/moved"));
    }

    void shared_library_snapshot()
    {
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        QSqlQuery q;
        QVERIFY(q.exec("WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<4100) "
                       "INSERT INTO Songs(song_id,file_path,file_name,title,artist,album) "
                       "SELECT i,'/test/'||i,i||'.wav','歌曲 '||i,'歌手','专辑 '||(i%3) FROM ids"));
        manager.paths()->reload();
        manager.tracks()->prepare();
        QTRY_VERIFY(manager.paths()->ready() && manager.tracks()->snapshot());
        using mode = ::library_grouping;
        auto first = manager.library()->request(mode::album);
        auto same = manager.library()->request(mode::album);
        first.waitForFinished();
        QVERIFY(first.result());
        QCOMPARE(first.result().get(), same.result().get());
        QVERIFY(first.result()->rows.isEmpty());
        music_library_model reference(nullptr);
        reference.load(manager.get_library_songs(), mode::album, false);
        QCOMPARE(first.result()->paths(), reference.paths());
        emit manager.library_updated(library_changes::links());
        QCOMPARE(manager.library()->request(mode::album).result().get(), first.result().get());

        music_library_view view(&manager);
        view.set_grouping(mode::album);
        view.show();
        QCOMPARE(view.song_paths(), reference.paths());
        auto* model = static_cast<music_library_model*>(view.model());
        view.set_filter("歌曲 4099");
        QCOMPARE(model->rowCount(), 1);
        view.set_filter({});
        const QString file = "/test/4099";
        view.setCurrentIndex(model->find_song(file));
        QVERIFY(q.exec("UPDATE Songs SET title='新歌',album='新专辑' WHERE song_id=4099"));
        emit manager.songs_scanned({{file, {2000, "新歌", "歌手", "新专辑", 4099}}});
        QTRY_COMPARE(view.currentIndex().parent().data(Qt::UserRole).toString(), QString("新专辑"));
        view.set_filter("新歌");
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->find_song(file).data().toString(), QString("新歌"));
        view.set_filter({});
        reference.load(manager.get_library_songs(), mode::album, false);
        QCOMPARE(view.song_paths(), reference.paths());
        auto updated = manager.library()->request(mode::album).result();
        QVERIFY(updated && updated != first.result());
        QCOMPARE(updated->paths(), reference.paths());
        QVERIFY(first.result()->paths() != updated->paths());

        const auto initial = manager.tracks()->snapshot();
        QVERIFY(q.exec("UPDATE Songs SET title='批量更新' WHERE song_id BETWEEN 1 AND 512"));
        QMap<QString, scanned_song> batch;
        for (int i = 1; i <= 512; ++i)
            batch.insert(QString("/test/%1").arg(i), {1000, "批量更新", "歌手", QString("专辑 %1").arg(i % 3), i});
        emit manager.songs_scanned(batch);
        view.song_paths();
        QTRY_VERIFY(manager.tracks()->snapshot() && manager.tracks()->snapshot() != initial);
        view.set_filter("批量更新");
        int matches = 0;
        for (int row = 0; row < model->rowCount(); ++row) matches += model->rowCount(model->index(row, 0));
        QCOMPARE(matches, 512);
        view.set_filter({});
        QVERIFY(q.exec("UPDATE Songs SET file_path='/moved' WHERE song_id=4099"));
        library_changes renamed;
        renamed.renamed.insert(file, "/moved");
        emit manager.library_changed(renamed);
        QVERIFY(view.song_paths().contains("/moved"));
        QCOMPARE(view.currentIndex().data(Qt::UserRole).toString(), QString("/moved"));
    }

    void library_order_blocks()
    {
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        QSqlQuery q;
        QVERIFY(q.exec("WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<12000) "
                       "INSERT INTO Songs(song_id,file_path,file_name,title,artist,album,duration_ms) "
                       "SELECT i,'/blocks/'||i,i||'.wav',printf('%06d',i),'a','r',1000 FROM ids"));
        const auto file = QSqlDatabase::database().databaseName();
        const auto read = [&](::library_grouping mode) { return library_catalog::read(file, mode, {}); };
        const auto check = [&](::library_grouping mode)
        {
            const auto incremental = library_catalog::read(file, mode, {}, {}, library_catalog::detail::order_only);
            QVERIFY(incremental);
            const auto result = read(mode);
            QVERIFY(result);
            QCOMPARE(incremental->ids, result->ids);
            QCOMPARE(incremental->groups.size(), result->groups.size());
            for (int i = 0; i < result->groups.size(); ++i)
                QCOMPARE(incremental->groups.at(i).members, result->groups.at(i).members);
            music_library_model reference(nullptr);
            reference.load(manager.get_library_songs(), mode, false);
            QCOMPARE(result->paths(), reference.paths());
            const auto reopened = library_catalog::read(file, mode, {}, {}, library_catalog::detail::order_only);
            QVERIFY(reopened);
            QStringList paths;
            for (const auto& group : std::as_const(reopened->groups))
                for (auto pos : group.members) paths.append(result->rows.at(pos).path);
            QCOMPARE(paths, reference.paths());
        };
        using mode = ::library_grouping;
        for (auto m : {mode::none, mode::artist, mode::album}) QVERIFY(read(m));
        QVERIFY(q.exec("UPDATE Songs SET title='005001!',artist='A',album='s' WHERE song_id=5000"));
        check(mode::none);
        const auto delta = file + ".order-0.delta";
        QVERIFY(QFileInfo(delta).size() > 0);
        QVERIFY(QFileInfo(delta).size() < QFileInfo(file + ".order-0").size() / 2);
        QVERIFY(QFile::resize(delta, 5));
        check(mode::none);
        check(mode::artist);
        check(mode::album);
        QVERIFY(q.exec("DELETE FROM Songs WHERE song_id BETWEEN 6144 AND 7167"));
        QVERIFY(q.exec("INSERT INTO Songs(song_id,file_path,file_name,title,artist,album,duration_ms) "
                       "VALUES(18000,'/blocks/extra','e.wav','000002','b','s',1000)"));
        for (auto m : {mode::none, mode::artist, mode::album}) check(m);
    }

    void library_cached_order()
    {
        const QLocale original;
        DEFER(QLocale::setDefault(original));
        QLocale::setDefault(QLocale::c());
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        QSqlQuery q;
        QVERIFY(q.exec("INSERT INTO Songs(song_id,file_path,file_name,title,artist,album,duration_ms) VALUES "
                       "(2,'/b','b.wav','Song 2','B','Record',1000),(5,'/a','a.wav','Song 10','A','Record',2000)"));
        const auto file = QSqlDatabase::database().databaseName();
        int previews = 0;
        music_library_model model(nullptr);
        const auto read = [&](::library_grouping mode)
        {
            return library_catalog::read(file, mode, {}, [&](auto order)
            {
                ++previews;
                model.install(std::move(*order));
            });
        };
        using group = ::library_grouping;
        auto cold = read(group::none);
        QVERIFY(cold);
        QCOMPARE(previews, 0);
        auto hot = read(group::none);
        QVERIFY(hot);
        QCOMPARE(previews, 1);
        QCOMPARE(hot->paths(), cold->paths());
        QCOMPARE(model.index(0, 0).data(Qt::UserRole).toString(), hot->paths().first());
        QCOMPARE(model.find_song("/b").data().toString(), QString("Song 2"));
        QCOMPARE(model.find_song("/b").data(kArtistRole).toString(), QString("B"));
        model.filter("b.wav");
        model.install(std::move(*hot));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.index(0, 0).data().toString(), QString("Song 2"));
        model.filter({});

        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
        QCOMPARE(read(group::none)->paths().first(), QString("/b"));
        QCOMPARE(previews, 1);
        QCOMPARE(read(group::artist)->paths().first(), QString("/a"));
        QCOMPARE(previews, 1);
        QVERIFY(read(group::artist));
        QCOMPARE(previews, 2);
        QCOMPARE(model.find_song("/a").parent().data(Qt::UserRole).toString(), QString("A"));
        QVERIFY(q.exec("UPDATE Songs SET artist='Z',title='First' WHERE song_id=5"));
        QCOMPARE(read(group::artist)->paths().first(), QString("/b"));
        QCOMPARE(read(group::none)->paths().first(), QString("/a"));
        QCOMPARE(previews, 2);
        QVERIFY(QFile::resize(file + ".order-0", 65));
        QCOMPARE(read(group::none)->paths().first(), QString("/a"));
        QCOMPARE(previews, 2);
        QVERIFY(q.exec("UPDATE Songs SET file_path='/new',duration_ms=3000 WHERE song_id=5"));
        auto changed = read(group::none);
        QCOMPARE(previews, 3);
        QCOMPARE(model.index(0, 0).data(Qt::UserRole).toString(), QString("/new"));
        QCOMPARE(changed->rows.last().duration_ms, 3000);
        QVERIFY(q.exec("DELETE FROM Songs WHERE song_id=2"));
        QCOMPARE(read(group::none)->paths(), QStringList{"/new"});
        QCOMPARE(previews, 3);
    }

    // 音乐库按显示的歌名自然排序，歌名相同再按歌手、文件名；播放顺序与显示一致。
    void large_library_order()
    {
        const QLocale original;
        DEFER(QLocale::setDefault(original));
        const QStringList titles{"a", "A", "第 10 首", "第 2 首", "听歌", "É", "é", "R&amp;B", "R&B", "🎵", ""};
        QList<Song> songs;
        QList<LibrarySong> library;
        for (int i = 0; i < 4096; ++i)
        {
            const int n = i * 7919 % 4096;
            songs.append({QString("/order/%1").arg(i), QString("Song %1.wav").arg(n % 9), 1000,
                          titles.at(n % titles.size()), QString("歌手 %1").arg(n % 7), "专辑"});
            library.append({songs.last(), {}, i + 1});
        }
        for (const auto& locale : {QLocale::c(), QLocale(QLocale::Chinese, QLocale::China)})
        {
            QLocale::setDefault(locale);
            QStringList expected;
            for (auto pos : sorted_song_order(songs)) expected.append(songs.at(pos).file_path);
            music_library_model model(nullptr);
            model.load(library, library_grouping::none, false);
            QCOMPARE(model.paths(), expected);
            model.regroup(library_grouping::album);
            QCOMPARE(model.paths(), expected);
            model.filter("R&B");
            QVERIFY(model.rowCount() > 0);
            QCOMPARE(model.rowCount(model.index(0, 0)), 2 * (4096 / titles.size()));
        }
    }

    void short_song_queries()
    {
        music_library_model model(nullptr);
        const Song first{"/first", "a.wav", 1000, "9 Y9 AX9", "ΟΣ", "🎵LIVE"};
        const Song other{"/other", "b.wav", 1000, "AX0 Y9", "ΟΑ", "🎶"};
        model.load({{first, {}, 1}, {other, {}, 2}}, library_grouping::none, false);
        for (const auto& query : QStringList{"x9", "ax9", "ος", "🎵", "🎵Live"})
        {
            model.filter(query);
            QCOMPARE(model.rowCount(), 1);
            QCOMPARE(model.index(0, 0).data(Qt::UserRole).toString(), first.file_path);
        }
        model.filter("z9");
        QCOMPARE(model.rowCount(), 0);
        model.filter({});
        QCOMPARE(model.rowCount(), 2);
    }

    void library_title_order()
    {
        const QStringList paths = tagged_songs({{"order-1.mp3", "Song 10", "甲"}, {"order-2.mp3", "song 2", "Zed"}, {"order-3.mp3", "Song 2", "Beta"},
                                                {"order-5.mp3", "Song 1", "Same"}, {"order-4.mp3", "Song 1", "Same"}, {"Song 3.mp3", "", ""}});
        const QStringList expected{paths[4], paths[3], paths[2], paths[1], paths[5], paths[0]};
        // Qt 的 QCollator 在 C 区域设置下忽略数字顺序，按用户常见的中文环境测试。
        const QLocale old_locale;
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
        DEFER(QLocale::setDefault(old_locale));
        playlist_manager manager;
        manager.initialize_and_load();
        QVERIFY(manager.add_songs_to_library(paths));
        music_library_view view(&manager);
        view.show();
        QTRY_COMPARE_WITH_TIMEOUT(view.song_paths(), expected, 3000);
        QCOMPARE(view.model()->index(0, 0).data().toString(), QString("Song 1"));
        QCOMPARE(view.model()->index(0, 0).data(kArtistRole).toString(), QString("Same"));
        QCOMPARE(view.model()->index(4, 0).data().toString(), QString("Song 3"));
        QCOMPARE(view.model()->index(4, 0).data(kArtistRole).toString(), QString());
        for (const QString& part : {paths[4], QString("Song 1"), QString("Same")}) QVERIFY(view.model()->index(0, 0).data(Qt::ToolTipRole).toString().contains(part));

        // 按歌手或专辑分组时，仍能按歌手搜到。
        view.set_grouping(music_library_view::grouping::artist);
        view.set_filter("same");
        view.focus_first_match();
        QCOMPARE(view.currentIndex().data().toString(), QString("Song 1"));
        view.set_grouping(music_library_view::grouping::album);
        view.focus_first_match();
        QCOMPARE(view.currentIndex().data(kArtistRole).toString(), QString("Same"));
        view.set_grouping(music_library_view::grouping::none);
        emit manager.songs_scanned({{paths[0], {5000, "Song 1", "Same", ""}},
                                    {paths[4], {4000, "Song 20", "Beta", ""}}});
        QCOMPARE(view.song_paths(), QStringList({paths[0], paths[3], paths[2], paths[1], paths[5], paths[4]}));
        QCOMPARE(view.model()->rowCount(), 2);
        QCOMPARE(view.model()->index(0, 0).data(Qt::UserRole).toString(), paths[0]);
        QCOMPARE(view.model()->index(1, 0).data(Qt::UserRole).toString(), paths[3]);
        view.set_filter({});
        emit manager.songs_scanned({{paths[2], {7000, "Song 2", "zz", ""}}});
        QCOMPARE(view.song_paths(), QStringList({paths[0], paths[3], paths[1], paths[2], paths[5], paths[4]}));
    }

    void sort_playlist_by_title()
    {
        const QStringList paths = tagged_songs({{"sort-1.mp3", "Song 10", "甲"}, {"sort-2.mp3", "song 2", "Zed"}, {"sort-3.mp3", "Song 2", "Beta"}});
        const QLocale old_locale;
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
        DEFER(QLocale::setDefault(old_locale));
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        QVERIFY(manager->add_songs_to_playlist(id, paths));
        QTRY_COMPARE_WITH_TIMEOUT(unscanned_songs(), 0, 3000);
        playlist_row* group = window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0);
        const auto shown = [group]
        {
            QStringList result;
            for (int i = 0; i < group->childCount(); ++i) result.append(group->child(i)->data(0, Qt::UserRole).toString());
            return result;
        };
        // 导入顺序不因扫描出歌名而改变。
        QCOMPARE(shown(), paths);
        QVERIFY(manager->sort_playlist(id));
        QCOMPARE(shown(), QStringList({paths[2], paths[1], paths[0]}));
    }

    // 扫描完成后歌单页就地更新歌名和歌手，选中、展开、滚动和播放标记都保留。
    void song_titles_scanned_in_place()
    {
        QList<QStringList> songs;
        for (int i = 0; i < 40; ++i) songs.append({QString("place-%1.mp3").arg(i), QString("歌名%1").arg(i), "周杰伦"});
        const QStringList paths = tagged_songs(songs);
        playlist_window window;
        window.show();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, paths));
        playlist_row* group = tree->topLevelItem(0);
        playlist_row* item = group->child(30);
        QCOMPARE(item->text(0), QString("place-30"));
        group->setExpanded(true);
        tree->setCurrentItem(item);
        item->set_playing(true);
        tree->scrollToItem(item, QAbstractItemView::PositionAtCenter);
        const int scroll = tree->verticalScrollBar()->value();
        QVERIFY(scroll > 0);
        QCOMPARE(item->text(0), QString("place-30"));

        QTRY_COMPARE_WITH_TIMEOUT(item->text(0), QString("歌名30"), 5000);
        QCOMPARE(group->child(30), item);
        QCOMPARE(item->data(0, kArtistRole).toString(), QString("周杰伦"));
        QVERIFY(item->text(1) != "--:--");
        for (const QString& part : {paths[30], QString("歌名30"), QString("周杰伦")}) QVERIFY(item->data(0, Qt::ToolTipRole).toString().contains(part));
        QVERIFY(group->isExpanded());
        QCOMPARE(tree->selectedItems(), QList<playlist_row*>{item});
        QCOMPARE(tree->currentItem(), item);
        QVERIFY(item->data(0, kPlayingRole).toBool());
        QCOMPARE(tree->verticalScrollBar()->value(), scroll);

        // 重新启动后直接从数据库显示。
        playlist_window restored;
        QCOMPARE(restored.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0)->child(30)->text(0), QString("歌名30"));
    }

    // 搜索期间扫描出的标签立即参与过滤，手动折叠的歌单不会被重新展开。
    void song_search_during_scan()
    {
        const QStringList paths = tagged_songs({{"during-1.mp3", "夜曲", "周杰伦"}, {"during-2.mp3", "红豆", "王菲"}});
        playlist_window window;
        window.show();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("其他"));
        const auto lists = manager->get_all_playlists();
        auto* search = window.findChild<QLineEdit*>("songSearchEdit");
        search->setText("周杰伦");
        QVERIFY(manager->add_songs_to_playlist(lists[0].id, paths));
        playlist_row* first = tree->topLevelItem(0);
        playlist_row* other = tree->topLevelItem(1);
        QVERIFY(first->isHidden());
        QTRY_VERIFY_WITH_TIMEOUT(!first->isHidden(), 3000);
        QVERIFY(first->isExpanded());
        QVERIFY(!first->child(0)->isHidden());
        QVERIFY(first->child(1)->isHidden());
        QVERIFY(other->isHidden());

        const QStringList more = tagged_songs({{"during-3.mp3", "晴天", "周杰伦"}});
        QVERIFY(manager->add_songs_to_playlist(lists[1].id, more));
        first->setExpanded(false);
        QTRY_VERIFY_WITH_TIMEOUT(!other->isHidden(), 3000);
        QVERIFY(other->isExpanded());
        QVERIFY(!first->isExpanded());

        // 歌名、歌手和完整文件名都能搜到。
        for (const char* keyword : {"红豆", "王菲", "during-2.MP3"})
        {
            search->setText(keyword);
            QVERIFY(first->child(0)->isHidden());
            QVERIFY(!first->child(1)->isHidden());
            QVERIFY(other->isHidden());
        }
    }

    // 逐键输入、退格、换词、刷新标签和重建歌单之后，结果都与逐首匹配一致；清空后恢复全部歌曲和展开状态。
    void song_search_incremental()
    {
        const QStringList paths = tagged_songs({{"step-1.mp3", "夜曲", "Jay Chou"}, {"step-2.mp3", "夜的第七章", "JAY"},
                                                {"step-3.mp3", "红豆", "王菲"}, {"step-4.mp3", "Jaywalk", "Élan"}});
        playlist_window window;
        window.show();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QAbstractItemModelTester tester(tree->model(), QAbstractItemModelTester::FailureReportingMode::QtTest);
        QCOMPARE(tree->topLevelItemCount(), 1);
        auto* search = window.findChild<QLineEdit*>("songSearchEdit");
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("其他"));
        QVERIFY(manager->create_new_playlist("空"));
        const auto lists = manager->get_all_playlists();
        QVERIFY(manager->add_songs_to_playlist(lists[0].id, paths.first(3)));
        QVERIFY(manager->add_songs_to_playlist(lists[1].id, paths.last(2)));
        playlist_row* first = tree->topLevelItem(0);
        playlist_row* other = tree->topLevelItem(1);
        playlist_row* empty = tree->topLevelItem(2);
        QTRY_VERIFY_WITH_TIMEOUT(first->child(2)->text(0) == "红豆" && other->child(1)->text(0) == "Jaywalk", 5000);
        first->setExpanded(false);
        other->setExpanded(true);
        empty->setExpanded(false);
        window.findChild<QPushButton*>("searchButton")->click();

        // 返回显示的歌曲数，隐藏状态与逐首匹配不符时返回 -1。
        const auto shown = [&]
        {
            const QString keyword = search->text().trimmed();
            int total = 0;
            for (int i = 0; i < tree->topLevelItemCount(); ++i)
            {
                auto* playlist = tree->topLevelItem(i);
                int visible = 0;
                for (int j = 0; j < playlist->childCount(); ++j)
                {
                    const bool match = playlist->child(j)->data(0, kSearchTextRole).toString().contains(keyword, Qt::CaseInsensitive);
                    if (playlist->child(j)->isHidden() == match) return -1;
                    visible += match;
                }
                if (playlist->isHidden() != (!keyword.isEmpty() && visible == 0)) return -1;
                total += visible;
            }
            return total;
        };
        const auto type = [&](const QString& text, const QList<int>& expected)
        {
            for (int i = 0; i < text.size(); ++i)
            {
                QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, text.mid(i, 1));
                QApplication::sendEvent(search, &press);
                if (shown() != expected[i]) return false;
            }
            return true;
        };
        const auto erase = [&](const QList<int>& expected)
        {
            return std::all_of(expected.begin(), expected.end(), [&](int count)
            {
                QTest::keyClick(search, Qt::Key_Backspace);
                return shown() == count;
            });
        };

        // 大小写不敏感，末尾空格不影响结果；退格后重新显示歌曲。
        QVERIFY(type("jAy C", {3, 3, 3, 3, 1}));
        QVERIFY(erase({3, 3, 3, 3}));
        QVERIFY(type("X", {0}));
        QVERIFY(erase({3}));
        // 换成不相关的词，以及在开头插入文字。
        search->setText("红豆");
        QCOMPARE(shown(), 2);
        search->setText("e\u0301LAN");
        QVERIFY(first->isHidden());
        QVERIFY(!other->isHidden());
        QVERIFY(other->child(0)->isHidden());
        QVERIFY(!other->child(1)->isHidden());
        search->setText("éLAN");
        QCOMPARE(shown(), 1);
        search->setText("曲");
        QCOMPARE(shown(), 1);
        search->setCursorPosition(0);
        QVERIFY(type("夜", {1}));
        QTest::keyClick(search, Qt::Key_Delete);
        QCOMPARE(shown(), 2);

        // 标签改变后立即按新标签过滤，之后仍可继续输入和退格；手动折叠的歌单保持折叠，选中的歌曲不变。
        QVERIFY(first->isExpanded());
        QVERIFY(other->isHidden());
        playlist_row* selected = first->child(1);
        tree->setCurrentItem(selected);
        first->setExpanded(false);
        const int duration_width = tree->columnWidth(1);
        const auto scan = [&](const QString& path, qint64 duration, const QString& title)
        {
            emit manager->songs_scanned({{path, scanned_song{duration, title, "新歌手", {}}}});
        };
        scan(paths[0], 1000, "晨曲");
        QCOMPARE(shown(), 1);
        scan(paths[2], 360000000, "夜空");
        QCOMPARE(shown(), 3);
        QVERIFY(!first->isExpanded());
        QVERIFY(other->isExpanded());
        QVERIFY(tree->columnWidth(1) > duration_width);
        scan(paths[2], 1000, "夜空");
        QCOMPARE(tree->columnWidth(1), duration_width);
        QVERIFY(type("空", {2}));
        QVERIFY(erase({3, 5}));
        QVERIFY(first->child(1) == selected && selected->isSelected());

        // 过滤期间重建歌单，新节点继续参与后续的输入和退格。
        QVERIFY(type("夜空", {3, 2}));
        QVERIFY(manager->add_songs_to_playlist(lists[1].id, {paths[1]}));
        QCOMPARE(other->childCount(), 3);
        const int rebuilt = shown();
        QVERIFY(rebuilt >= 0);
        QTest::keyClick(search, Qt::Key_Backspace);
        QVERIFY(shown() > rebuilt);
        search->clear();
        QCOMPARE(shown(), 6);
        QVERIFY(!first->isExpanded());
        QVERIFY(other->isExpanded());
        QVERIFY(!empty->isExpanded());

        // 刷新标签时会发出信号，监听者此时清空搜索也能正确恢复。
        search->setText("夜空");
        connect(tree->model(), &QAbstractItemModel::dataChanged, search, &QLineEdit::clear);
        scan(paths[2], 1000, "晴天");
        QVERIFY(search->text().isEmpty());
        QCOMPARE(shown(), 6);
        QVERIFY(!first->isExpanded());
        QVERIFY(other->isExpanded());
    }

    // 歌手画在歌名之后；宽度不够时先省略歌手，再省略歌名。各种状态下两者都清晰可读。
    void song_row_text()
    {
        playlist_view songs;
        const Song multiline{"/a/分行.mp3", "  &amp;曲名.mp3", 12345, "  标题\n第二行", "歌手 &lt;A&gt;", "专辑\n "};
        auto* entry = songs.playlists()->append(1, "测试", {multiline})->child(0);
        QCOMPARE(entry->text(0), QString("标题 第二行"));
        QCOMPARE(entry->data(0, kArtistRole).toString(), QString("歌手 <A>"));
        QCOMPARE(entry->data(0, kAlbumRole).toString(), QString("专辑"));
        QCOMPARE(entry->data(0, Qt::ToolTipRole).toString(), song_tooltip_lines(multiline).join('\n'));
        QCOMPARE(entry->data(0, kSearchTextRole).toString(), QString("&曲名.mp3\n  标题\n第二行\n歌手 <A>\n专辑"));

        auto restore = preserve_theme();
        for (const app_theme theme : {app_theme::dark, app_theme::light, app_theme::xp, app_theme::mac})
        {
            save_theme(theme);
            playlist_window window;
            window.show();
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            bool mark_playing = false;
            const auto row = [&](const Song& song, QStyle::State state, int width)
            {
                auto* list = tree->topLevelItem(0);
                tree->playlists()->replace(list, {1, "歌单", {song}});
                list->setExpanded(true);
                list->child(0)->set_playing(mark_playing);
                const auto index = tree->playlists()->index_of(list->child(0));
                QStyleOptionViewItem option;
                option.initFrom(tree);
                option.widget = tree;
                option.state = state;
                option.rect = QRect(0, 0, width, 40);
                QImage image(option.rect.size(), QImage::Format_RGB32);
                image.fill(theme == app_theme::dark ? QColor("#141518") : theme == app_theme::light ? QColor("#FBFBFC") : QColor("#FFFFFF"));
                QPainter painter(&image);
                tree->itemDelegate()->paint(&painter, option, index);
                return image;
            };
            Song song{"/a/x.mp3", "x.mp3", 0, "沉默是金", "张国荣", {}};
            Song untagged = song;
            untagged.artist.clear();
            // 两种歌曲的像素从哪一列开始不同，即歌手的起始位置；相同时为 -1。
            const auto artist_left = [&](QStyle::State state, int width)
            {
                const QImage with = row(song, state, width);
                const QImage without = row(untagged, state, width);
                for (int x = 0; x < width; ++x)
                {
                    for (int y = 0; y < with.height(); ++y)
                    {
                        if (with.pixel(x, y) != without.pixel(x, y)) return x;
                    }
                }
                return -1;
            };
            for (const bool playing : {false, true})
            {
                mark_playing = playing;
                for (const auto state : {QStyle::State_Enabled, QStyle::State_Selected, QStyle::State_MouseOver})
                {
                    const int split = artist_left(state, 400);
                    QVERIFY(split > 40);
                    const QImage image = row(song, state, 400);
                    const QColor background = image.pixelColor(390, 4);
                    QVERIFY(text_contrast(image.copy(kGroupArrowWidth, 5, split - kGroupArrowWidth, 30), background) >= 4.5);
                    QVERIFY(text_contrast(image.copy(split, 5, 390 - split, 30), background) >= 4.5);
                }
            }
            mark_playing = false;

            // 放不下歌手时整行与没有歌手的歌曲相同，歌名保持完整或被省略。
            const int split = artist_left(QStyle::State_Enabled, 400);
            QCOMPARE(artist_left(QStyle::State_Enabled, split + 8), -1);
            song.artist = QString("很长的歌手名").repeated(20);
            const QImage narrow = row(song, QStyle::State_Enabled, 300);
            QCOMPARE(narrow.copy(0, 0, split - 2, 40), row(song, QStyle::State_Enabled, 400).copy(0, 0, split - 2, 40));
            QCOMPARE(text_contrast(narrow.copy(290, 5, 10, 30), narrow.pixelColor(295, 4)), 1.0);
            song.title = untagged.title = QString("很长的歌名").repeated(20);
            QCOMPARE(artist_left(QStyle::State_Enabled, 300), -1);
        }
    }

    // 时长、歌名和分组标题共用基线，不受中文后备字体影响。
    void song_row_baseline()
    {
        playlist_window window;
        window.show();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* group = tree->topLevelItem(0);
        tree->playlists()->replace(group, {1, "歌单1", {{"/a", "a", 71000, "歌曲1", {}, {}}, {"/b", "b", 71000, "Song1", {}, {}}}});
        auto* song = group->child(0);
        auto* latin = group->child(1);
        group->setExpanded(true);
        // 抗锯齿和字重会影响笔画底部的像素，直接记录绘制数字时的基线。
        class text_engine final : public QPaintEngine
        {
        public:
            qreal baseline = -1;
            bool begin(QPaintDevice*) override { return true; }
            bool end() override { return true; }
            Type type() const override { return User; }
            void updateState(const QPaintEngineState&) override {}
            void drawPixmap(const QRectF&, const QPixmap&, const QRectF&) override {}
            void drawTextItem(const QPointF& point, const QTextItem& text) override
            {
                if (text.text().contains('1')) baseline = point.y();
            }
        };
        class text_device final : public QImage
        {
        public:
            using QImage::QImage;
            mutable text_engine engine;
            QPaintEngine* paintEngine() const override { return &engine; }
        };
        const auto baseline = [&](playlist_row* item, int column)
        {
            QStyleOptionViewItem option;
            option.initFrom(tree);
            option.widget = tree;
            option.rect = QRect(0, 0, tree->columnWidth(column), tree->visualItemRect(item).height());
            text_device device(option.rect.size(), QImage::Format_RGB32);
            QPainter painter(&device);
            tree->itemDelegate()->paint(&painter, option, tree->playlists()->index_of(item, column));
            return device.engine.baseline;
        };
        const qreal duration = baseline(song, 1);
        QVERIFY(duration > 0);
        QCOMPARE(baseline(song, 0), duration);
        QCOMPARE(baseline(latin, 0), duration);
        QCOMPARE(baseline(group, 0), duration);
    }

    // 刷新会重建列表，之前选中的歌曲（含不相邻的和分组内的）应保持选中，且不多选。
    void library_selection_kept()
    {
        QStringList paths;
        for (int i = 0; i < 6; ++i)
        {
            paths.append(temp_.filePath(QString("keep-%1.wav").arg(i)));
            QVERIFY(QFile::copy(tone_, paths.last()));
        }
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->add_songs_to_library(paths));
        window.findChild<QPushButton*>("libraryTabButton")->click();
        auto* view = window.findChild<music_library_view*>("musicLibraryView");
        const auto selected = [view]
        {
            QStringList result;
            for (const auto& item : view->selectionModel()->selectedRows()) result.append(item.data(Qt::UserRole).toString());
            result.sort();
            return result;
        };
        const QStringList chosen{paths[0], paths[1], paths[3], paths[5]};
        for (const auto mode : {music_library_view::grouping::none, music_library_view::grouping::artist})
        {
            view->set_grouping(mode);
            view->clearSelection();
            for (const auto& item : library_rows(view))
            {
                if (chosen.contains(item.data(Qt::UserRole).toString()))
                    view->selectionModel()->select(item, QItemSelectionModel::Rows | QItemSelectionModel::Select);
            }
            QCOMPARE(selected(), chosen);
            emit manager->library_changed();
            QCOMPARE(selected(), chosen);
            view->selectAll();
            emit manager->library_changed();
            QCOMPARE(selected(), paths);
        }
        view->set_grouping(music_library_view::grouping::none);
        view->setCurrentIndex(view->model()->index(0, 0));
        view->set_filter("keep-3");
        QCOMPARE(view->model()->rowCount(), 1);
        QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::ControlModifier,
                          view->visualRect(view->model()->index(0, 0)).center());
        view->set_filter({});
        QCOMPARE(selected(), QStringList({paths[0], paths[3]}));
        view->set_filter("keep-5");
        view->clearSelection();
        view->set_filter({});
        QVERIFY(selected().isEmpty());
    }

    void library_song_paths()
    {
        const QString a1 = temp_.filePath("paths-1.mp3");
        const QString a2 = temp_.filePath("paths-2.mp3");
        const QString a3 = temp_.filePath("paths-3.mp3");
        encode({"-i", tone_, "-t", "1", "-metadata", "artist=B", a1});
        encode({"-i", tone_, "-t", "1", "-metadata", "artist=A", a2});
        encode({"-i", tone_, "-t", "1", "-metadata", "artist=B", a3});
        playlist_manager manager;
        manager.initialize_and_load();
        music_library_view view(&manager);
        QVERIFY(manager.add_songs_to_library({a3, a1, a2}));

        // 从未显示过也能取得最新数据，过滤不影响结果。
        QCOMPARE(view.song_paths(), QStringList({a1, a2, a3}));
        view.set_filter("paths-3");
        QVERIFY(view.contains_path(a1));
        QVERIFY(!view.contains_path(temp_.filePath("absent.mp3")));
        QCOMPARE(view.song_paths(), QStringList({a1, a2, a3}));

        // 分组后按分组顺序排列，折叠的分组仍计入。
        view.set_grouping(music_library_view::grouping::artist);
        QTRY_COMPARE_WITH_TIMEOUT(view.song_paths(), QStringList({a2, a1, a3}), 3000);
        view.collapse(view.model()->index(1, 0));
        QCOMPARE(view.song_paths(), QStringList({a2, a1, a3}));

        QVERIFY(manager.delete_songs_from_library({a1}));
        QVERIFY(!view.isVisible());
        QVERIFY(!view.contains_path(a1));
        QCOMPARE(view.song_paths(), QStringList({a2, a3}));
        view.set_grouping(music_library_view::grouping::none);
    }

    void library_long_duration()
    {
        const QString path = temp_.filePath("library-long.flac");
        encode({"-f", "lavfi", "-i", "anullsrc=r=1000:cl=mono:n=8192", "-t", "36610",
                "-compression_level", "0", "-frame_size", "8192", "-threads", "1", path});
        playlist_manager manager;
        manager.initialize_and_load();
        music_library_view view(&manager);
        view.resize(520, 400);
        view.show();
        QVERIFY(manager.add_songs_to_library({path}));
        QTRY_COMPARE_WITH_TIMEOUT(view.model()->index(0, 1).data().toString(), QString("10:10:10"), 5000);

        // 列宽要容纳播放时的粗体文字和绘制时两侧共 16 像素的边距。
        QFont font = view.font();
        font.setPointSize(11);
        font.setBold(true);
        QVERIFY(view.columnWidth(1) - 16 >= QFontMetrics(font).horizontalAdvance("10:10:10"));
    }

    void library_playing_mark()
    {
        const QString other = temp_.filePath("playing-other.wav");
        QVERIFY(QFile::copy(tone_, other));
        playlist_manager manager;
        manager.initialize_and_load();
        QVERIFY(manager.add_songs_to_library({tone_, other}));
        music_library_view view(&manager);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const auto playing = [&]
        {
            QStringList paths;
            for (const auto& item : library_rows(&view))
                if (item.data(kPlayingRole).toBool()) paths.append(item.data(Qt::UserRole).toString());
            return paths;
        };
        const auto song_item = [&](const QString& path)
        {
            for (const auto& item : library_rows(&view))
                if (item.data(Qt::UserRole).toString() == path) return item;
            return QModelIndex{};
        };
        QTRY_VERIFY(song_item(other).siblingAtColumn(1).data().toString() != "--:--" && song_item(tone_).siblingAtColumn(1).data().toString() != "--:--");
        QCoreApplication::processEvents();

        // 不重建节点，且时长列一并重绘。
        const QPersistentModelIndex item = song_item(other);
        paint_recorder recorder;
        view.viewport()->installEventFilter(&recorder);
        view.set_playing_path(other);
        QCOMPARE(playing(), QStringList({other}));
        QCOMPARE(song_item(other), item);
        const QPoint duration_cell = view.visualRect(song_item(other).siblingAtColumn(1)).center();
        QTRY_VERIFY(recorder.painted.contains(duration_cell));
        view.set_playing_path(tone_);
        QCOMPARE(playing(), QStringList({tone_}));

        QVERIFY(manager.create_new_playlist("刷新"));
        QCOMPARE(playing(), QStringList({tone_}));
        view.set_grouping(music_library_view::grouping::artist);
        QCOMPARE(playing(), QStringList({tone_}));
        view.set_playing_path(other);
        QCOMPARE(playing(), QStringList({other}));
        QVERIFY(song_item(other).parent().isValid());
        view.set_playing_path({});
        QCOMPARE(playing(), QStringList());
        view.set_grouping(music_library_view::grouping::none);
    }

    void library_row_height()
    {
        playlist_manager manager;
        manager.initialize_and_load();
        QVERIFY(manager.add_songs_to_library({tone_}));
        music_library_view view(&manager);
        view.resize(460, 400);
        view.show();
        const auto row_height = [&] { return view.visualRect(view.model()->index(0, 0)).height(); };
        QCOMPARE(row_height(), 40);
        view.resize(459, 400);
        QCOMPARE(row_height(), 34);
        view.resize(460, 400);
        QCOMPARE(row_height(), 40);

        // 隐藏期间改变宽度，再次显示时生效。
        view.hide();
        view.resize(340, 400);
        view.show();
        QCOMPARE(row_height(), 34);
    }

    void library_empty_hint()
    {
        playlist_manager manager;
        manager.initialize_and_load();
        music_library_view view(&manager);
        view.resize(520, 400);
        view.show();
        auto* hint = view.findChild<QWidget*>("listEmptyHint");
        auto* text = view.findChild<QLabel*>("listEmptyHintText");
        auto* button = view.findChild<QPushButton*>("listEmptyHintButton");
        QVERIFY(hint != nullptr && hint->isVisible());
        QCOMPARE(text->text(), QString("音乐库还是空的，添加音乐后会显示在这里"));
        QCOMPARE(button->text(), QString("添加音乐"));
        QList<QPushButton*> requested;
        connect(&view, &music_library_view::add_requested, &view, [&](QPushButton* source) { requested.append(source); });
        QTest::mouseClick(button, Qt::LeftButton);
        QCOMPARE(requested, QList<QPushButton*>({button}));

        // 在提示上点右键，仍打开列表的菜单。
        QStringList entries, maintenance;
        QTimer inspect_menu;
        connect(&inspect_menu, &QTimer::timeout, &view, [&]
        {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menu == nullptr) return;
            for (auto* action : menu->actions())
            {
                entries.append(action->text());
                if (action->text() == "音乐库维护")
                    for (auto* child : action->menu()->actions()) maintenance.append(child->text());
            }
            menu->close();
        });
        inspect_menu.start(10);
        const QPoint position(20, 20);
        QContextMenuEvent menu_event(QContextMenuEvent::Mouse, position, hint->mapToGlobal(position));
        QApplication::sendEvent(hint, &menu_event);
        inspect_menu.stop();
        QCOMPARE(entries, QStringList({"分组方式", "响度均衡", "", "刷新音乐库", "音乐库维护", "智能去重"}));
        QCOMPARE(maintenance, QStringList({"更新全部歌曲信息", "清理失效歌曲"}));

        QVERIFY(manager.add_songs_to_library({tone_}));
        QVERIFY(!hint->isVisible());
        for (const auto mode : {music_library_view::grouping::none, music_library_view::grouping::artist})
        {
            view.set_grouping(mode);
            view.set_filter(" 没有这首 ");
            QVERIFY(hint->isVisible());
            QCOMPARE(text->text(), QString("没有找到匹配“没有这首”的歌曲"));
            QVERIFY(!button->isVisible());
            view.set_filter({});
            QVERIFY(!hint->isVisible());
        }
        view.set_grouping(music_library_view::grouping::none);

        view.set_filter("没有这首");
        QVERIFY(manager.delete_songs_from_library({tone_}));
        QVERIFY(hint->isVisible());
        QVERIFY(button->isVisible());
    }

    void library_confirm_buttons()
    {
        const QString missing = temp_.filePath("confirm-missing.wav");
        playlist_manager manager;
        manager.initialize_and_load();
        QVERIFY(manager.add_songs_to_library({tone_, missing}));
        music_library_view view(&manager);
        view.show();
        const auto answer = [&](const char* slot, QMessageBox::StandardButton choice)
        {
            QString action;
            QTimer respond;
            connect(&respond, &QTimer::timeout, &view, [&]
            {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                if (box == nullptr) return;
                action = box->button(QMessageBox::Yes)->text();
                box->button(choice)->click();
            });
            respond.start(10);
            QMetaObject::invokeMethod(&view, slot);
            if (!QTest::qWaitFor([&] { return !action.isEmpty(); }, 3000)) return QString{};
            return action;
        };
        QCOMPARE(answer("on_cleanup_invalid_action", QMessageBox::Cancel), QString("移除"));
        QCOMPARE(manager.get_library_songs().size(), 2);
        QCOMPARE(answer("on_cleanup_invalid_action", QMessageBox::Yes), QString("移除"));
        QTRY_COMPARE(manager.get_library_songs().size(), 1);

        view.selectAll();
        QCOMPARE(answer("on_delete_action", QMessageBox::Cancel), QString("移除"));
        QCOMPARE(manager.get_library_songs().size(), 1);
        QCOMPARE(answer("on_delete_action", QMessageBox::Yes), QString("移除"));
        QVERIFY(manager.get_library_songs().isEmpty());
    }

    void cleanup_invalid_files()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("清理测试"));
        const auto lists = manager->get_all_playlists();
        const qint64 first = lists.first().id;
        const qint64 second = lists.last().id;
        QVERIFY(manager->add_songs_to_playlist(first, {tone_, temp_.filePath("cleanup-missing-a.wav")}));
        QVERIFY(manager->add_songs_to_playlist(second, {temp_.filePath("cleanup-missing-b.wav")}));

        QTimer confirm;
        accept_question_boxes(confirm, &window);
        QSignalSpy cleaned(manager->maintenance(), &library_maintenance::cleaned);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_cleanup_invalid_action"));
        QTRY_COMPARE(cleaned.size(), 1);
        confirm.stop();

        const Playlist kept = manager->get_playlist_by_id(first);
        QCOMPARE(kept.songs.size(), 1);
        QCOMPARE(kept.songs.first().file_path, tone_);
        QCOMPARE(manager->get_playlist_by_id(second).songs.size(), 0);
        QVERIFY(QFileInfo::exists(tone_));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QCOMPARE(tree->topLevelItem(0)->childCount(), 1);
        QCOMPARE(tree->topLevelItem(1)->childCount(), 0);
    }

    void transfer_songs()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("目标"));
        const auto lists = manager->get_all_playlists();
        const qint64 source_id = lists.first().id;
        const qint64 target_id = lists.last().id;
        QStringList paths;
        for (int i = 0; i < 3; ++i)
        {
            paths.append(temp_.filePath(QString("transfer-%1.wav").arg(i)));
        }
        QVERIFY(manager->add_songs_to_playlist(source_id, paths));
        QVERIFY(manager->add_songs_to_playlist(target_id, {paths[2]}));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* source = tree->topLevelItem(0);

        window.show();
        source->setExpanded(true);
        QStringList menu_entries;
        QTimer inspect_menu;
        connect(&inspect_menu, &QTimer::timeout, &window, [&]
        {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menu == nullptr) return;
            for (auto* action : menu->actions())
            {
                menu_entries.append(action->text());
                if (action->menu() != nullptr)
                {
                    for (auto* target : action->menu()->actions()) menu_entries.append(action->text() + "/" + target->text());
                }
            }
            menu->close();
        });
        inspect_menu.start(10);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_song_tree_context_menu_requested",
                                          Q_ARG(QPoint, tree->visualItemRect(source->child(0)).center())));
        inspect_menu.stop();
        QVERIFY(menu_entries.contains("添加到歌单/目标"));
        QVERIFY(menu_entries.contains("移动到歌单/目标"));
        QVERIFY(menu_entries.contains("从歌单移除"));
        tree->clearSelection();

        source->child(0)->setSelected(true);
        source->child(2)->setSelected(true);
        choose_song_menu_action(window, source->child(0), "添加到歌单", "目标");
        // 已在目标歌单中的歌曲不重复添加，复制保留源歌单。
        QStringList target_paths;
        for (const auto& song : manager->get_playlist_by_id(target_id).songs) target_paths.append(song.file_path);
        QCOMPARE(target_paths, QStringList({paths[2], paths[0]}));
        QCOMPARE(manager->get_playlist_by_id(source_id).songs.size(), 3);

        tree->clearSelection();
        source->child(1)->setSelected(true);
        source->child(2)->setSelected(true);
        choose_song_menu_action(window, source->child(1), "移动到歌单", "目标");
        target_paths.clear();
        for (const auto& song : manager->get_playlist_by_id(target_id).songs) target_paths.append(song.file_path);
        QCOMPARE(target_paths, QStringList({paths[2], paths[0], paths[1]}));
        const auto remaining = manager->get_playlist_by_id(source_id).songs;
        QCOMPARE(remaining.size(), 1);
        QCOMPARE(remaining.first().file_path, paths[0]);
        QCOMPARE(tree->topLevelItem(0)->childCount(), 1);
        QCOMPARE(tree->topLevelItem(1)->childCount(), 3);

        QCOMPARE(manager->transfer_songs({target_id, source_id, {paths[1], paths[2], paths[1]}, song_transfer::copy, 0}),
                 transfer_result::success);
        QStringList ordered;
        for (const auto& song : manager->get_playlist_by_id(source_id).songs) ordered.append(song.file_path);
        QCOMPARE(ordered, QStringList({paths[2], paths[1], paths[0]}));
    }

    void song_search()
    {
        playlist_window window;
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 first_id = manager->get_all_playlists().first().id;
        QVERIFY(manager->create_new_playlist("其他"));
        QVERIFY(manager->create_new_playlist("空"));
        const qint64 other_id = manager->get_all_playlists().at(1).id;
        QVERIFY(manager->add_songs_to_playlist(first_id, {temp_.filePath("alpha.wav"), temp_.filePath("beta.wav")}));
        QVERIFY(manager->add_songs_to_playlist(other_id, {temp_.filePath("Alphabet.wav")}));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* first = tree->topLevelItem(0);
        auto* other = tree->topLevelItem(1);
        auto* empty = tree->topLevelItem(2);
        other->setExpanded(true);
        auto* search = window.findChild<QLineEdit*>("songSearchEdit");
        QVERIFY(search != nullptr);
        QVERIFY(!search->isVisible());

        QTest::keyClick(&window, Qt::Key_F, Qt::ControlModifier);
        QVERIFY(search->isVisible());
        QVERIFY(search->hasFocus());
        QTest::keyClicks(search, "ALPHA");
        QVERIFY(!first->isHidden());
        QVERIFY(first->isExpanded());
        QVERIFY(!first->child(0)->isHidden());
        QVERIFY(first->child(1)->isHidden());
        QVERIFY(!other->isHidden());
        QVERIFY(empty->isHidden());

        // 过滤期间歌单刷新，新节点同样按关键字过滤。
        QVERIFY(manager->add_songs_to_playlist(first_id, {temp_.filePath("alpha2.wav"), temp_.filePath("gamma.wav")}));
        first = tree->topLevelItem(0);
        QCOMPARE(first->childCount(), 4);
        QVERIFY(!first->child(2)->isHidden());
        QVERIFY(first->child(3)->isHidden());

        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(tree->currentItem(), first->child(0));
        QVERIFY(tree->hasFocus());

        // 清除按钮只在有文字时显示，点击后恢复全部歌曲，搜索框仍打开。
        auto* clear_button = search->findChild<QToolButton*>();
        QVERIFY(clear_button != nullptr);
        QVERIFY(clear_button->isVisible());
        QTest::mouseClick(clear_button, Qt::LeftButton);
        QVERIFY(search->text().isEmpty());
        QVERIFY(search->isVisible());
        QVERIFY(!clear_button->isVisible());
        QVERIFY(!first->child(1)->isHidden());
        QTest::keyClicks(search, "ALPHA");
        QVERIFY(clear_button->isVisible());

        search->setFocus();
        QTest::keyClick(search, Qt::Key_Escape);
        QVERIFY(!search->isVisible());
        QVERIFY(search->text().isEmpty());
        QVERIFY(!empty->isHidden());
        QVERIFY(!first->child(1)->isHidden());
        QVERIFY(!first->isExpanded());
        QVERIFY(other->isExpanded());
    }

    void drag_songs()
    {
        playlist_window window;
        window.resize(540, 740);
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("目标"));
        const auto lists = manager->get_all_playlists();
        const qint64 source_id = lists.first().id;
        const qint64 target_id = lists.last().id;
        QStringList paths;
        for (int i = 0; i < 4; ++i)
        {
            paths.append(temp_.filePath(QString("drag-%1.wav").arg(i)));
        }
        QVERIFY(manager->add_songs_to_playlist(source_id, paths));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* source = tree->topLevelItem(0);
        source->setExpanded(true);
        QTest::qWait(50);
        const auto order = [&](qint64 id)
        {
            QStringList result;
            for (const auto& song : manager->get_playlist_by_id(id).songs) result.append(song.file_path);
            return result;
        };
        const auto drop_at = [&](const QPoint& position)
        {
            QVERIFY(QMetaObject::invokeMethod(&window, "handle_song_drop", Q_ARG(QPoint, position)));
        };

        source->child(0)->setSelected(true);
        const QRect third = tree->visualItemRect(source->child(2));
        drop_at(QPoint(third.center().x(), third.bottom() - 2));
        QTRY_COMPARE(order(source_id), QStringList({paths[1], paths[2], paths[0], paths[3]}));
        QCOMPARE(source->childCount(), 4);
        QVERIFY(source->child(2)->isSelected());

        tree->clearSelection();
        source->child(3)->setSelected(true);
        const QRect first = tree->visualItemRect(source->child(0));
        drop_at(QPoint(first.center().x(), first.top() + 2));
        QTRY_COMPARE(order(source_id), QStringList({paths[3], paths[1], paths[2], paths[0]}));

        tree->clearSelection();
        source->child(0)->setSelected(true);
        drop_at(tree->visualItemRect(tree->topLevelItem(1)).center());
        QTRY_COMPARE(order(target_id), QStringList({paths[3]}));
        QCOMPARE(order(source_id), QStringList({paths[1], paths[2], paths[0]}));
    }

    void drop_external_files()
    {
        playlist_window window;
        window.resize(540, 740);
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("目标"));
        const qint64 first_id = manager->get_all_playlists().first().id;
        const qint64 target_id = manager->get_all_playlists().last().id;
        QDir root(temp_.path());
        QVERIFY(root.mkpath("drop/sub"));
        const QString nested = root.filePath("drop/sub/b.wav");
        const QString top = root.filePath("drop/a.WAV");
        const QString single = root.filePath("single.wav");
        for (const auto& path : {nested, top, single})
        {
            QVERIFY(QFile::copy(tone_, path));
        }
        QFile note(root.filePath("drop/readme.txt"));
        QVERIFY(note.open(QFile::WriteOnly));
        note.close();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const QPoint target_row = tree->visualItemRect(tree->topLevelItem(1)).center();
        const QList<QUrl> urls{QUrl::fromLocalFile(root.filePath("drop")), QUrl::fromLocalFile(single)};
        QVERIFY(QMetaObject::invokeMethod(&window, "handle_file_drop", Q_ARG(QList<QUrl>, urls), Q_ARG(QPoint, target_row)));
        const auto paths = [&](qint64 id)
        {
            QStringList result;
            for (const auto& song : manager->get_playlist_by_id(id).songs) result.append(song.file_path);
            return result;
        };
        QTRY_COMPARE(paths(target_id), QStringList({top, nested, single}));
        QVERIFY(paths(first_id).isEmpty());
    }

    void transfer_failure()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("目标"));
        const auto lists = manager->get_all_playlists();
        QVERIFY(manager->add_songs_to_playlist(lists.first().id, {tone_}));
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 3000);
        window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0)->child(0)->setSelected(true);
        const auto before = database_snapshot();
        QSqlQuery query;
        QVERIFY(query.exec("CREATE TRIGGER reject_move BEFORE INSERT ON PlaylistSongs "
                           "BEGIN SELECT RAISE(ABORT, 'injected move failure'); END"));
        QTimer close_warning;
        accept_question_boxes(close_warning, &window);
        choose_song_menu_action(window, window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0)->child(0), "移动到歌单", "目标");
        close_warning.stop();
        QCOMPARE(database_snapshot(), before);
        QVERIFY(query.exec("DROP TRIGGER reject_move"));
        QVERIFY(query.exec("CREATE TRIGGER reject_remove BEFORE DELETE ON PlaylistSongs "
                           "BEGIN SELECT RAISE(ABORT, 'injected delete failure'); END"));
        QCOMPARE(manager->transfer_songs({lists.first().id, lists.last().id, {tone_}, song_transfer::move}),
                 transfer_result::write_failed);
        QCOMPARE(database_snapshot(), before);
        QCOMPARE(window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0)->childCount(), 1);
    }

    void system_theme_restore()
    {
        auto restore = preserve_theme();
        app_settings settings;
        settings.remove("appearance");
        // 兼容旧配置，只保存了当前主题，尚无夜间模式记录。
        save_theme(app_theme::xp);
        playlist_window window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const QSize initial_size = window.size();
        auto* close = window.findChild<QWidget*>("windowCloseButton");
        QVERIFY(close != nullptr);
        const auto close_on_left = [&] { return close->mapTo(&window, QPoint()).x() < 20; };
        for (const auto light : {app_theme::xp, app_theme::mac, app_theme::light})
        {
            if (light != app_theme::xp) apply_app_theme(light);
            apply_system_theme(true);
            QCOMPARE(current_theme(), app_theme::dark);
            QTRY_VERIFY(!close_on_left());
            apply_system_theme(true);
            apply_system_theme(false);
            QCOMPARE(current_theme(), light);
            QCOMPARE(saved_theme(), light);
            QTRY_COMPARE(close_on_left(), light == app_theme::mac);
            QCOMPARE(window.size(), initial_size);
        }

        apply_system_theme(true);
        apply_app_theme(app_theme::mac);
        apply_system_theme(true);
        QCOMPARE(current_theme(), app_theme::mac);
        apply_app_theme(app_theme::dark);
        apply_system_theme(false);
        QCOMPARE(current_theme(), app_theme::mac);
        QTRY_VERIFY(close_on_left());

        apply_system_theme(true);
        settings.setValue("appearance/lightTheme", "dark");
        apply_system_theme(false);
        QCOMPARE(current_theme(), app_theme::light);
    }

    void theme_toggle()
    {
        auto restore = preserve_theme();
        app_settings settings;
        save_theme(app_theme::light);

        playlist_window window;
        window.show();
        auto* button = window.findChild<QPushButton*>("themeButton");
        QVERIFY(button != nullptr);
        QCOMPARE(current_theme(), app_theme::light);
        QCOMPARE(button->toolTip(), QString("切换主题"));
        // 主题按钮在歌词按钮右侧，切换主题后仍在原处附近，可以接着切换。
        const auto beside_lyrics = [&]
        {
            const auto* neighbor = window.findChild<QPushButton*>("lyricsButton");
            const QPoint gap = button->mapTo(&window, QPoint()) - neighbor->mapTo(&window, QPoint(neighbor->width(), 0));
            return gap.y() == 0 && gap.x() > 0 && gap.x() < 12;
        };
        QTRY_VERIFY(beside_lyrics());
        // 关闭菜单而不选择时保持原来的主题。
        QCOMPARE(choose_theme(window, {}), QStringList{"亮色模式"});
        QCOMPARE(current_theme(), app_theme::light);
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTest::qWait(50);
        const QImage original = window.grab().toImage();
        QCOMPARE(choose_theme(window, "暗色模式"), QStringList{"亮色模式"});
        QCOMPARE(current_theme(), app_theme::dark);
        QVERIFY(qApp->styleSheet().contains("#141518"));
        QCOMPARE(settings.value("appearance/theme").toString(), QString("dark"));
        auto* volume = window.findChild<volume_meter*>();
        auto* lyrics = window.findChild<lyrics_widget*>();
        QCOMPARE(volume->property("trackColor").value<QColor>(), QColor("#4A4E55"));
        QCOMPARE(lyrics->property("normalColor").value<QColor>(), QColor("#9499A2"));
        QCOMPARE(lyrics->property("activeColor").value<QColor>(), QColor("#8CC3FF"));
        // 为亮色背景设计的深色图标在暗色主题下要换成浅色，否则几乎看不见。
        const auto brightest = [](const QPixmap& pixmap)
        {
            const QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
            int lightness = 0;
            for (int y = 0; y < image.height(); ++y)
            {
                for (int x = 0; x < image.width(); ++x)
                {
                    const QColor color = image.pixelColor(x, y);
                    if (color.alpha() > 200) lightness = qMax(lightness, color.lightness());
                }
            }
            return lightness;
        };
        const auto child_with_tip = [&window](const QString& tip) -> QWidget*
        {
            for (auto* widget : window.findChildren<QWidget*>())
            {
                if (widget->toolTip() == tip) return widget;
            }
            return nullptr;
        };
        auto* next = qobject_cast<QPushButton*>(child_with_tip("下一首"));
        auto* volume_button = qobject_cast<QPushButton*>(child_with_tip("静音"));
        QVERIFY(next != nullptr && volume_button != nullptr);
        QVERIFY2(brightest(next->icon().pixmap(18, 18)) > 180, qPrintable(QString::number(brightest(next->icon().pixmap(18, 18)))));
        QVERIFY(brightest(volume_button->icon().pixmap(18, 18)) > 180);
        const QSize before = window.size();

        // XP 主题作用于整个窗口：蓝色标题栏上的白色图标、米色面板、白色列表。
        QCOMPARE(choose_theme(window, "XP 风格"), QStringList{"暗色模式"});
        QCOMPARE(current_theme(), app_theme::xp);
        QCOMPARE(settings.value("appearance/theme").toString(), QString("xp"));
        QCOMPARE(window.size(), before);
        QCOMPARE(lyrics->property("activeColor").value<QColor>(), QColor("#0B4FCE"));
        QCOMPARE(brightest(window.findChild<QPushButton*>("windowCloseButton")->icon().pixmap(18, 18)), 255);
        QCoreApplication::processEvents();
        const QImage classic = window.grab().toImage();
        const QColor caption = classic.pixelColor(window.width() / 2, 18);
        QVERIFY2(caption.blue() > 180 && caption.red() < 40, qPrintable(caption.name()));
        QCOMPARE(classic.pixelColor(window.width() / 2, window.height() - 6), QColor("#ECE9D8"));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QCOMPARE(classic.pixelColor(tree->mapTo(&window, QPoint(tree->width() / 2, tree->height() - 10))), QColor(Qt::white));
        QCOMPARE(saved_theme(), app_theme::xp);
        // 启动时直接使用该主题，与切换过来的画面相同。
        const auto same_after_restart = [&window]
        {
            playlist_window restarted;
            restarted.show();
            return QTest::qWaitFor([&] { return restarted.grab().toImage() == window.grab().toImage(); }, 2000);
        };
        QVERIFY(same_after_restart());

        // Mac 主题的窗口按钮在左侧，依次为关闭、最小化、最大化，标题居中。
        QCOMPARE(choose_theme(window, "Mac 风格"), QStringList{"XP 风格"});
        QCOMPARE(current_theme(), app_theme::mac);
        QCOMPARE(window.size(), before);
        QCoreApplication::processEvents();
        const auto rect_of = [&window](const char* name)
        {
            auto* widget = window.findChild<QWidget*>(name);
            return QRect(widget->mapTo(&window, QPoint()), widget->size());
        };
        QVERIFY(beside_lyrics());
        QVERIFY(rect_of("windowCloseButton").left() < 20);
        QVERIFY(rect_of("windowCloseButton").right() < rect_of("windowMinButton").left());
        QVERIFY(rect_of("windowMinButton").right() < rect_of("windowMaxButton").left());
        QVERIFY(!window.findChild<QWidget*>("appLogo"));
        auto* title = window.findChild<QLabel*>("appTitleText");
        QVERIFY(title);
        QCOMPARE(title->text(), QString("MusicPlayer"));
        QVERIFY(rect_of("windowMaxButton").right() < rect_of("appTitleText").left());
        const int title_center = rect_of("appTitleText").center().x();
        QVERIFY2(qAbs(title_center - window.width() / 2) <= 6, qPrintable(QString::number(title_center)));
        QVERIFY(same_after_restart());

        QCOMPARE(choose_theme(window, "亮色模式"), QStringList{"Mac 风格"});
        QTRY_VERIFY(rect_of("appTitleText").left() < 20);
        QCOMPARE(current_theme(), app_theme::light);
        QCOMPARE(window.size(), before);
        QCOMPARE(settings.value("appearance/theme").toString(), QString("light"));
        QCOMPARE(volume->property("trackColor").value<QColor>(), QColor("#CDCFD4"));
        QCOMPARE(lyrics->property("normalColor").value<QColor>(), QColor("#5B616B"));
        QVERIFY(brightest(next->icon().pixmap(18, 18)) < 100);
        QVERIFY(brightest(volume_button->icon().pixmap(18, 18)) < 100);
        QCOMPARE(lyrics->property("activeColor").value<QColor>(), QColor("#0D5DBC"));
        // 切换一圈后不残留其他主题的字体、尺寸和颜色。
        QTRY_COMPARE(window.grab().toImage(), original);

        // 旧版本只保存是否使用暗色；无法识别的主题按没有保存处理。
        settings.remove("appearance/theme");
        settings.setValue("appearance/dark", true);
        QCOMPARE(saved_theme(), app_theme::dark);
        settings.setValue("appearance/theme", "unknown");
        QCOMPARE(saved_theme(), app_theme::dark);
        settings.remove("appearance/dark");
        QCOMPARE(saved_theme(), app_theme::light);
    }

    // 各主题绘制窗口时 Qt 都不报告绘图错误。
    // 窗口最窄时，各主题下列表上方的按钮都完整显示、互不重叠。
    void toolbar_fits_narrow_window()
    {
        auto restore = preserve_theme();
        for (const app_theme theme : {app_theme::light, app_theme::dark, app_theme::xp, app_theme::mac})
        {
            save_theme(theme);
            playlist_window window;
            window.resize(340, 480);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            QCOMPARE(window.width(), 340);
            int right = 0;
            for (const char* name : {"libraryTabButton", "playlistTabButton", "searchButton", "addMusicButton", "lyricsButton", "themeButton"})
            {
                auto* button = window.findChild<QPushButton*>(name);
                const int left = button->mapTo(&window, QPoint()).x();
                QVERIFY2(left > right, name);
                QVERIFY2(button->width() >= button->minimumSizeHint().width(), name);
                right = left + button->width() - 1;
            }
            QVERIFY2(right < window.width() - 5, qPrintable(QString::number(right)));
        }
    }

    void theme_paint_warnings()
    {
        static QStringList warnings;
        warnings.clear();
        for (const app_theme theme : {app_theme::light, app_theme::dark, app_theme::xp, app_theme::mac})
        {
            save_theme(theme);
            const QtMessageHandler previous = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& message)
            {
                if (message.startsWith("QPainter")) warnings.append(message);
            });
            DEFER(qInstallMessageHandler(previous));
            playlist_window window;
            window.show();
            QTest::qWait(100);
            window.grab();
        }
        QVERIFY2(warnings.isEmpty(), qPrintable(QString("%1 条，例如 %2").arg(warnings.size()).arg(warnings.value(0))));
    }

    // XP 和 Mac 主题的图标有各自的画法，不只是换颜色；在各自的背景上都看得清。
    void theme_icon_shapes()
    {
        const QStringList names{"add",  "chevron-down", "chevron-right", "clear",  "lyrics",     "lyrics-active", "lyrics-unavailable", "next",   "pause",
                                "play", "previous",     "repeat",        "repeat-one", "search", "sequential",    "shuffle",            "stop",   "theme",  "volume",
                                "volume-muted"};
        const auto alpha_of = [](const QString& name) { return themed_icon(":/icons/" + name + ".svg").pixmap(24, 24).toImage().convertToFormat(QImage::Format_Alpha8); };
        playlist_window window;
        for (const QString& name : names)
        {
            apply_app_theme(app_theme::light);
            const QImage common = alpha_of(name);
            apply_app_theme(app_theme::dark);
            QCOMPARE(alpha_of(name), common);
            apply_app_theme(app_theme::xp);
            QVERIFY2(alpha_of(name) != common, qPrintable(name));
            apply_app_theme(app_theme::mac);
            QVERIFY2(alpha_of(name) != common, qPrintable(name));
        }
        for (const app_theme theme : {app_theme::xp, app_theme::mac})
        {
            apply_app_theme(theme);
            const QColor background(theme == app_theme::xp ? "#ECE9D8" : "#E8E8E8");
            for (const QString& name : names)
            {
                // 不可用状态的图标有意画得较淡。
                if (name == "lyrics-unavailable") continue;
                QImage image(24, 24, QImage::Format_RGB32);
                image.fill(background);
                QPainter painter(&image);
                themed_icon(":/icons/" + name + ".svg").paint(&painter, image.rect());
                painter.end();
                QVERIFY2(text_contrast(image, background) >= 3, qPrintable(name));
            }
        }
    }

    void popup_theme_contrast()
    {
        auto restore = preserve_theme();
        for (const app_theme theme : {app_theme::dark, app_theme::light, app_theme::xp, app_theme::mac})
        {
            save_theme(theme);
            playlist_window window;
            const QColor expected(theme == app_theme::dark ? "#141518" : theme == app_theme::xp ? "#ECE9D8" : theme == app_theme::mac ? "#E8E8E8" : "#FBFBFC");

            QMessageBox box(QMessageBox::Question, "删除歌单", "确定删除歌单吗？", QMessageBox::Yes | QMessageBox::Cancel, &window);
            box.show();
            const QImage box_image = box.grab().toImage();
            QCOMPARE(box_image.pixelColor(2, 2), expected);
            auto* message = box.findChild<QLabel*>("qt_msgbox_label");
            QVERIFY(message != nullptr);
            QVERIFY(text_contrast(box_image.copy(QRect(message->mapTo(&box, QPoint()), message->size())), expected) >= 4.5);

            auto* editor = new quick_editor("新建歌单", &window);
            editor->show();
            const QImage editor_image = editor->grab().toImage();
            QCOMPARE(editor_image.pixelColor(4, 4), expected);
            auto* confirm = editor->findChild<QPushButton*>();
            const QImage button_image = editor_image.copy(QRect(confirm->mapTo(editor, QPoint()), confirm->size()));
            QVERIFY(text_contrast(button_image, button_image.pixelColor(button_image.width() / 2, 4)) >= 4.5);
            editor->close();
        }
    }

    void list_row_background()
    {
        auto restore = preserve_theme();
        // 经由歌单加载行，让空列表提示与实际内容同步。
        {
            playlist_manager manager;
            manager.initialize_and_load();
            const qint64 id = manager.get_all_playlists().first().id;
            QStringList paths;
            for (int i = 0; i < 3; ++i)
            {
                paths.append(temp_.filePath(QString("歌曲%1.wav").arg(i)));
                QVERIFY(QFile::copy(tone_, paths.last()));
            }
            QVERIFY(manager.add_songs_to_playlist(id, paths));
            QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 3000);
        }
        for (const app_theme theme : {app_theme::dark, app_theme::light, app_theme::xp, app_theme::mac})
        {
            save_theme(theme);
            playlist_window window;
            window.show();
            window.resize(540, 740);
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            auto* group = tree->topLevelItem(0);
            group->setExpanded(true);
            window.activateWindow();
            tree->setFocus();
            QTRY_VERIFY(tree->hasFocus());
            QCOMPARE(group->childCount(), 3);
            const QList<playlist_row*> songs{group->child(0), group->child(1), group->child(2)};
            songs[1]->set_playing(true);

            // 圆角色块内避开文字的上下两条像素；颜色不一致时返回无效颜色。
            const auto background = [tree](playlist_row* item)
            {
                const QImage image = viewport_image(tree);
                const QRect row = tree->visualItemRect(item);
                const qreal scale = image.devicePixelRatio();
                const int inset = qRound(14 * scale);
                const int top = qRound((row.top() + 4) * scale);
                const int bottom = qRound((row.bottom() - 4) * scale);
                const QColor color = image.pixelColor(inset, top);
                for (int x = inset; x < image.width() - inset; ++x)
                {
                    if (image.pixelColor(x, top) != color || image.pixelColor(x, bottom) != color) return QColor();
                }
                return color;
            };

            tree->setCurrentItem(songs[0]);
            const QColor selected = background(songs[0]);
            const QColor playing = background(songs[1]);
            const QColor normal = background(songs[2]);
            QVERIFY(selected.isValid() && playing.isValid() && normal.isValid());
            QVERIFY(selected != playing && selected != normal && playing != normal);

            // 正在播放的行被选中后，与只播放、只选中都能区分。
            tree->setCurrentItem(songs[1]);
            const QColor both = background(songs[1]);
            QVERIFY(both.isValid());
            QVERIFY(both != selected && both != playing && both != normal);

            tree->setCurrentItem(group);
            QCOMPARE(background(group), selected);
        }
    }

    // 任何封面颜色下文字都看得清；封面颜色只影响背景上半部分，没有封面时恢复纯色。
    void cover_tint()
    {
        for (const bool dark : {true, false})
        {
            const QColor base(dark ? "#141518" : "#FBFBFC");
            const QStringList texts = dark ? QStringList{"#F1F2F4", "#AEB3BB", "#8CC3FF", "#F1A4A0"} : QStringList{"#1D1F23", "#5B616B", "#0D5DBC", "#A23931"};
            for (int hue = 0; hue < 360; hue += 5)
            {
                for (const int saturation : {0, 60, 120, 180, 255})
                {
                    for (const int lightness : {5, 60, 128, 200, 250})
                    {
                        const QColor tint = app_frame::tinted(base, QColor::fromHsl(hue, saturation, lightness));
                        for (const QString& text : texts) QVERIFY2(contrast_ratio(QColor(text), tint) >= 4.5, qPrintable(text + tint.name()));
                    }
                }
            }
        }

        playlist_window window;
        window.show();
        auto* frame = window.findChild<app_frame*>();
        auto* player = window.findChild<player_window*>();
        const auto top = [&] { return window.grab().toImage().pixelColor(window.width() / 2, 2); };
        const auto bottom = [&] { return window.grab().toImage().pixelColor(5, window.height() - 4); };
        const auto close_to = [](const QColor& left, const QColor& right)
        {
            return qAbs(left.red() - right.red()) <= 2 && qAbs(left.green() - right.green()) <= 2 && qAbs(left.blue() - right.blue()) <= 2;
        };
        QCOMPARE(top(), frame->base_color());
        QImage red(20, 20, QImage::Format_RGB32);
        red.fill(Qt::red);
        QByteArray data;
        QBuffer buffer(&data);
        QVERIFY(buffer.open(QIODevice::WriteOnly) && red.save(&buffer, "PNG"));
        player->on_cover_art_updated(data);
        const QColor expected = app_frame::tinted(frame->base_color(), Qt::red);
        QVERIFY(!close_to(expected, frame->base_color()));
        QTRY_VERIFY(close_to(top(), expected));
        QCOMPARE(bottom(), frame->base_color());

        // 歌词盖住列表时，面板边缘两侧的背景颜色一致。
        auto* panel = window.findChild<QWidget*>("lyricsPanel");
        auto* lyrics_button = window.findChild<QPushButton*>("lyricsButton");
        lyrics_button->click();
        window.resize(540, 740);
        QTRY_COMPARE(panel->size(), window.findChild<playlist_view*>("songTreeWidget")->size());
        const QPoint edge = panel->mapTo(&window, QPoint());
        const QImage covered = window.grab().toImage();
        QVERIFY(!close_to(covered.pixelColor(edge), frame->base_color()));
        QVERIFY(close_to(covered.pixelColor(edge), covered.pixelColor(edge - QPoint(2, 0))));
        lyrics_button->click();

        // 切换主题后立即按新的底色重新计算。
        choose_theme(window, "暗色模式");
        QVERIFY(close_to(top(), app_frame::tinted(frame->base_color(), Qt::red)));
        QVERIFY(!close_to(top(), expected));
        // XP 和 Mac 主题的背景不随封面变色。
        choose_theme(window, "XP 风格");
        QCOMPARE(window.grab().toImage().pixelColor(5, 60), frame->base_color());
        choose_theme(window, "Mac 风格");
        QCOMPARE(window.grab().toImage().pixelColor(5, 60), frame->base_color());
        choose_theme(window, "亮色模式");
        QVERIFY(close_to(top(), expected));

        QVERIFY(QMetaObject::invokeMethod(player, "on_playback_stopped"));
        QTRY_COMPARE(top(), frame->base_color());
    }

    void group_arrow()
    {
        playlist_window window;
        window.show();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* group = tree->topLevelItem(0);
        const auto arrow = [tree, group]
        {
            const QRect row = tree->visualItemRect(group);
            return viewport_image(tree).copy(0, row.top(), kGroupArrowWidth, row.height());
        };
        const QImage empty = arrow();
        tree->playlists()->replace(group, {1, "歌单", {{"/a", "a", 60000, "歌曲", {}, {}}}});
        group->setExpanded(false);
        const QImage collapsed = arrow();
        group->setExpanded(true);
        const QImage expanded = arrow();
        const QColor background = empty.pixelColor(0, 0);
        // 背景渐变在行内可能差一级颜色。
        QVERIFY(text_contrast(empty, background) < 1.01);
        QVERIFY(text_contrast(collapsed, background) >= 3);
        QVERIFY(text_contrast(expanded, background) >= 3);
        QVERIFY(collapsed != expanded);
    }

    void default_cover_theme()
    {
        auto restore = preserve_theme();
        save_theme(app_theme::light);
        playlist_window window;
        window.show();
        auto* cover = window.findChild<QLabel*>("coverArtLabel");
        // 图标里最多的不透明颜色。
        const auto icon_color = [cover]
        {
            const QImage image = cover->pixmap().toImage().convertToFormat(QImage::Format_ARGB32);
            QHash<QRgb, int> counts;
            for (int y = 0; y < image.height(); ++y)
            {
                for (int x = 0; x < image.width(); ++x)
                {
                    if (qAlpha(image.pixel(x, y)) == 255) ++counts[image.pixel(x, y)];
                }
            }
            QRgb most = 0;
            for (auto it = counts.cbegin(); it != counts.cend(); ++it)
            {
                if (it.value() > counts.value(most)) most = it.key();
            }
            return QColor(most);
        };
        for (const QSize size : {QSize(540, 740), QSize(360, 480)})
        {
            window.resize(size);
            QTRY_COMPARE(cover->width(), size.width() == 540 ? 160 : 104);
            QCOMPARE(qRound(cover->pixmap().deviceIndependentSize().width()), cover->width() * 2 / 5);
            QCOMPARE(icon_color(), QColor("#1478E8"));
            choose_theme(window, "暗色模式");
            QCOMPARE(icon_color(), QColor("#61ACFA"));
            choose_theme(window, "XP 风格");
            QCOMPARE(icon_color(), QColor("#C25700"));
            choose_theme(window, "Mac 风格");
            QCOMPARE(icon_color(), QColor("#1F63C6"));
            choose_theme(window, "亮色模式");
            QCOMPARE(icon_color(), QColor("#1478E8"));
        }
    }

    // 没有封面的歌曲各有一张默认封面，重复播放时不变，背景跟着变色。
    void default_cover_per_song()
    {
        QSet<QByteArray> covers;
        for (int i = 0; i < 200; ++i)
        {
            const QString path = QString("/music/%1.mp3").arg(i);
            const QImage cover = default_cover(path);
            QCOMPARE(default_cover(path), cover);
            covers.insert(QByteArray(reinterpret_cast<const char*>(cover.constBits()), cover.sizeInBytes()));
        }
        QVERIFY(covers.size() > 150);

        const QString first = temp_.filePath("no-cover-1.wav");
        const QString second = temp_.filePath("no-cover-2.wav");
        QVERIFY(QFile::copy(tone_, first) && QFile::copy(tone_, second));
        playlist_window window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* controller = window.findChild<playback_controller*>();
        auto* label = window.findChild<QLabel*>("coverArtLabel");
        const QImage placeholder = label->pixmap().toImage();
        const auto play = [&](const QString& path)
        {
            QSignalSpy ready(controller, &playback_controller::cover_art_ready);
            controller->play_file(path, 0);
            return ready.wait(3000) ? label->pixmap().toImage() : QImage();
        };
        const QImage first_cover = play(first);
        QVERIFY(!first_cover.isNull() && first_cover != placeholder);
        QCOMPARE(first_cover.size(), label->size() * label->devicePixelRatioF());
        auto* frame = window.findChild<app_frame*>();
        QTRY_VERIFY(window.grab().toImage().pixelColor(window.width() / 2, 2) != frame->base_color());
        QVERIFY(play(second) != first_cover);
        QCOMPARE(play(first), first_cover);

        // 无法识别的封面图片同样换成默认封面。
        window.findChild<player_window*>()->on_cover_art_updated("broken");
        QCOMPARE(label->pixmap().toImage(), first_cover);
    }

    void keyboard_focus_visible()
    {
        auto restore = preserve_theme();
        for (const app_theme theme : {app_theme::dark, app_theme::light, app_theme::xp, app_theme::mac})
        {
            save_theme(theme);
            playlist_window window;
            window.show();
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            // 首次显示后还会按窗口宽度重排一次，等位置稳定再比较。
            QTest::qWait(50);
            for (const char* name : {"playPauseButton", "volumeButton", "libraryTabButton", "playlistTabButton"})
            {
                auto* button = window.findChild<QPushButton*>(name);
                window.findChild<playlist_view*>("songTreeWidget")->setFocus();
                QTRY_VERIFY(!button->hasFocus());
                const QImage before = button->grab().toImage();
                const QRect geometry = button->geometry();
                const QSize hint = button->sizeHint();
                button->setFocus();
                QTRY_VERIFY(button->hasFocus());
                const QImage after = button->grab().toImage();
                QCOMPARE(button->geometry(), geometry);
                QCOMPARE(button->sizeHint(), hint);
                int changed = 0;
                for (int y = 0; y < after.height(); ++y)
                {
                    for (int x = 0; x < after.width(); ++x)
                    {
                        if (contrast_ratio(before.pixelColor(x, y), after.pixelColor(x, y)) >= 3) ++changed;
                    }
                }
                QVERIFY2(changed >= button->width(), name);
            }
        }
    }

    void ui_controls()
    {
        const auto old_style = qApp->styleSheet();
        DEFER(qApp->setStyleSheet(old_style));
        QFile style(":/style/stylesheet.qss");
        QVERIFY(style.open(QFile::ReadOnly));
        qApp->setStyleSheet(QString::fromUtf8(style.readAll()));
        playlist_window window;
        window.show();
        window.resize(340, 400);
        QTest::qWait(50);
        auto* play = window.findChild<QPushButton*>("playPauseButton");
        QVERIFY(play != nullptr);
        QVERIFY(play->width() >= 40 && play->height() >= 40);
        for (auto* button : window.findChildren<QPushButton*>())
        {
            if (button->isVisible())
                QVERIFY(window.rect().contains(QRect(button->mapTo(&window, QPoint()), button->size())));
        }
        auto* volume = window.findChild<volume_meter*>();
        QVERIFY(volume != nullptr);
        const QRect volume_rect(volume->mapTo(&window, QPoint()), volume->size());
        const QRect play_rect(play->mapTo(&window, QPoint()), play->size());
        QVERIFY(volume_rect.center().y() >= play_rect.top() && volume_rect.center().y() <= play_rect.bottom());
        QVERIFY(volume_rect.left() > play_rect.right());
        QVERIFY(window.rect().contains(volume_rect));
        volume->setValue(50);
        QSignalSpy volume_changed(volume, &volume_meter::value_changed);
        QTest::keyClick(volume, Qt::Key_Right);
        QCOMPARE(volume->value(), 55);
        QCOMPARE(volume_changed.count(), 1);
        QTest::keyClick(volume, Qt::Key_End);
        QCOMPARE(volume->value(), 100);
        QTest::keyClick(volume, Qt::Key_Home);
        QCOMPARE(volume->value(), 0);
        auto* seek = window.findChild<QSlider*>("progressSlider");
        QVERIFY(seek != nullptr);
        QCOMPARE(seek->focusPolicy(), Qt::NoFocus);
        QTest::mouseClick(seek, Qt::LeftButton);
        QVERIFY(!seek->hasFocus());
        QVERIFY(qApp->styleSheet().contains("QSlider#progressSlider::add-page:horizontal"));
        auto* lyrics = window.findChild<lyrics_widget*>();
        QVERIFY(lyrics != nullptr);
        lyrics->set_lyrics({{0, "第一行中文歌词"}, {1000, "第二行中文歌词"}});
        QVERIFY(QMetaObject::invokeMethod(window.findChild<playback_controller*>(), "lyrics_updated",
                                          Q_ARG(QList<LyricLine>, QList<LyricLine>({{0, "第一行中文歌词"}}))));
        auto* lyrics_button = window.findChild<QPushButton*>("lyricsButton");
        QVERIFY(lyrics_button != nullptr);
        QVERIFY(!lyrics->isVisible());
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QVERIFY(tree != nullptr);
        const QRect original_list(tree->mapTo(&window, QPoint()), tree->size());
        QVERIFY(!lyrics_button->isCheckable());
        auto* panel = window.findChild<QWidget*>("lyricsPanel");
        QVERIFY(panel != nullptr);
        QVERIFY(!panel->isWindow());
        QVERIFY(window.findChild<QWidget*>("lyricsTitleBar") == nullptr);
        QVERIFY(window.findChild<QPushButton*>("lyricsWindowCloseButton") == nullptr);
        const QImage hidden_lyrics_icon = lyrics_button->icon().pixmap(20, 20).toImage();
        QVERIFY(!hidden_lyrics_icon.isNull());
        QCOMPARE(hidden_lyrics_icon, QIcon(":/icons/lyrics.svg").pixmap(20, 20).toImage());
        QCOMPARE(lyrics_button->accessibleName(), QString("显示歌词"));
        lyrics_button->click();
        QVERIFY(lyrics->isVisible());
        const QImage visible_lyrics_icon = lyrics_button->icon().pixmap(20, 20).toImage();
        QVERIFY(!visible_lyrics_icon.isNull());
        QCOMPARE(visible_lyrics_icon, QIcon(":/icons/lyrics-active.svg").pixmap(20, 20).toImage());
        QVERIFY(visible_lyrics_icon != hidden_lyrics_icon);
        QCOMPARE(lyrics_button->accessibleName(), QString("隐藏歌词"));
        QCOMPARE(window.size(), QSize(340 + panel->width(), 400));
        QVERIFY(window.rect().contains(QRect(panel->mapTo(&window, QPoint()), panel->size())));
        QCOMPARE(QRect(tree->mapTo(&window, QPoint()), tree->size()), original_list);
        lyrics_button->click();
        QTRY_VERIFY(!lyrics->isVisible());
        QCOMPARE(window.size(), QSize(340, 400));
        QCOMPARE(lyrics_button->icon().pixmap(20, 20).toImage(), hidden_lyrics_icon);
        QTRY_COMPARE(QRect(tree->mapTo(&window, QPoint()), tree->size()), original_list);
        auto* mode = window.findChild<QPushButton*>("modeButton");
        auto* player = window.findChild<player_window*>();
        player->set_playback_mode(playback_mode::ListLoop);
        QSignalSpy changed(player, &player_window::playback_mode_changed);
        for (int i = 0; i < 4; ++i) QTest::mouseClick(mode, Qt::LeftButton);
        QCOMPARE(changed.count(), 4);
        QCOMPARE(mode->toolTip(), QString("列表循环"));
        QVERIFY(!mode->property("active").toBool());
        auto* add = window.findChild<QPushButton*>("addMusicButton");
        QVERIFY(add != nullptr);
        QVERIFY(add->isVisible());
    }

    void keyboard_shortcuts()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        const QString second = temp_.filePath("shortcut-second.wav");
        QVERIFY(QFile::copy(tone_, second));
        QVERIFY(manager->add_songs_to_playlist(id, {tone_, second}));
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto* controller = window.findChild<playback_controller*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QSignalSpy started(controller, &playback_controller::playback_started);
        QSignalSpy paused(controller, &playback_controller::playback_paused);
        QSignalSpy seek(controller, &playback_controller::seek_completed);
        QSignalSpy progress(controller, &playback_controller::progress_updated);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::ListLoop)));

        QTest::keyClick(&window, Qt::Key_Space);
        QCOMPARE(started.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        QTest::keyClick(&window, Qt::Key_Space);
        QCOMPARE(paused.count(), 1);
        QVERIFY(paused.last().first().toBool());

        QTest::keyClick(&window, Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 1, 1000);
        const qint64 forward = seek.last().first().toLongLong();
        QVERIFY(forward >= 5000 && forward < 6500);
        QTest::keyClick(&window, Qt::Key_Left);
        QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 2, 1000);
        QCOMPARE(seek.last().first().toLongLong(), forward - 5000);

        // 暂停时进度不会自动更新，每次按键都应从上个目标继续跳转。
        QTest::keyClick(&window, Qt::Key_Right);
        QTest::keyClick(&window, Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 3, 1000);
        QCOMPARE(seek.last().first().toLongLong(), forward + 5000);

        // 中途在进度条选定绝对位置，覆盖前一个按键，再从该位置继续。
        QTest::keyClick(&window, Qt::Key_Left);
        controller->seek(1000);
        QTest::keyClick(&window, Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 4, 1000);
        QCOMPARE(seek.last().first().toLongLong(), 6000);
        QTest::keyClick(&window, Qt::Key_Left);
        QTest::keyClick(&window, Qt::Key_Left);
        QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 5, 1000);
        QCOMPARE(seek.last().first().toLongLong(), 0);

        QTest::keyClick(&window, Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(started.count(), 2);
        QCOMPARE(started.last().first().toString(), second);
        QTest::keyClick(&window, Qt::Key_Left, Qt::ControlModifier);
        QCOMPARE(started.count(), 3);
        QCOMPARE(started.last().first().toString(), tone_);

        // 音量条获得焦点时方向键调整音量，不触发跳转。
        auto* volume = window.findChild<volume_meter*>();
        volume->setValue(50);
        volume->setFocus();
        QTest::keyClick(volume, Qt::Key_Right);
        QCOMPARE(volume->value(), 55);
        QCOMPARE(seek.count(), 5);

        tree->setFocus();
        auto* playlist = tree->topLevelItem(0);
        tree->setCurrentItem(playlist->child(1));
        QTest::keyClick(tree, Qt::Key_Return);
        QCOMPARE(started.count(), 4);
        QCOMPARE(started.last().first().toString(), second);
        tree->setCurrentItem(playlist);
        const bool expanded = playlist->isExpanded();
        QTest::keyClick(tree, Qt::Key_Return);
        QCOMPARE(playlist->isExpanded(), !expanded);

        playlist->setExpanded(true);
        tree->clearSelection();
        playlist->child(0)->setSelected(true);
        QTest::keyClick(tree, Qt::Key_Delete);
        QCOMPARE(manager->get_playlist_by_id(id).songs.size(), 1);
        QCOMPARE(manager->get_playlist_by_id(id).songs.first().file_path, second);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void stale_ready_seek_callbacks()
    {
        playback_controller controller;
        constexpr qint64 first_session = 1;
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        // 新控制器的第一次 play_file 固定生成会话 1。
        controller.play_file(tone_);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        controller.play_file(tone_, 2000);
        QSignalSpy seek(&controller, &playback_controller::seek_finished);
        QVERIFY(QMetaObject::invokeMethod(&controller, "on_player_ready", Q_ARG(qint64, first_session)));
        QVERIFY(QMetaObject::invokeMethod(&controller, "on_player_seek_handled", Q_ARG(qint64, first_session)));
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty() && progress.last().first().toLongLong() >= 2000, 1500);
        QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 1, 1000);
        controller.stop();
        const int count = progress.count();
        QVERIFY(QMetaObject::invokeMethod(&controller, "on_player_ready", Q_ARG(qint64, qint64{2})));
        QVERIFY(QMetaObject::invokeMethod(&controller, "on_player_seek_handled", Q_ARG(qint64, qint64{2})));
        QTest::qWait(150);
        QCOMPARE(progress.count(), count);
        QVERIFY(!controller.is_media_loaded());
    }

    void library_views()
    {
        playlist_window window;
        window.show();
        auto* player = window.findChild<player_window*>();
        auto* duration = window.findChild<QLabel*>("durationLabel");
        player->update_track_info(0);
        QCOMPARE(duration->text(), QString("--:--"));
        player->update_track_info(266000);
        QCOMPARE(duration->text(), QString("4:26"));
        QCOMPARE(window.findChild<QLabel*>("timeLabel")->text(), QString("0:00"));
        player->update_track_info(3723000);
        QCOMPARE(duration->text(), QString("1:02:03"));
        player->update_progress(249000, 3723000);
        QCOMPARE(window.findChild<QLabel*>("timeLabel")->text(), QString("4:09"));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QTest::qWait(50);
        QVERIFY(tree->columnWidth(0) > tree->columnWidth(1) * 2);
        auto* controller = window.findChild<playback_controller*>();
        QSignalSpy progress(controller, &playback_controller::progress_updated);
        controller->play_file(tone_);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        const auto before = progress.last().first().toLongLong();
        QList<LyricLine> lines{{0, "第一行"}, {2000, "第二行"}, {6000, "第三行"}};
        QVERIFY(QMetaObject::invokeMethod(controller, "lyrics_updated", Q_ARG(QList<LyricLine>, lines)));
        auto* lyrics_button = window.findChild<QPushButton*>("lyricsButton");
        QVERIFY(lyrics_button != nullptr);
        lyrics_button->click();
        QVERIFY(window.findChild<lyrics_widget*>()->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(progress.last().first().toLongLong() > before, 1000);
        controller->pause_resume();
        QSignalSpy seek(controller, &playback_controller::seek_completed);
        controller->seek(3000);
        QTRY_VERIFY_WITH_TIMEOUT(!seek.isEmpty(), 1000);
        auto* progress_slider = window.findChild<QSlider*>("progressSlider");
        QTRY_VERIFY_WITH_TIMEOUT(progress_slider->value() >= 2900, 1000);
        QCOMPARE(window.findChild<lyrics_widget*>()->accessibleDescription(), QString("第二行"));
        QVERIFY(window.findChild<playlist_view*>("songTreeWidget")->isVisible());
        QVERIFY(QMetaObject::invokeMethod(window.findChild<lyrics_widget*>(), "line_clicked", Q_ARG(qint64, 6000)));
        QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 2, 1000);
        QVERIFY(seek.last().first().toLongLong() >= 6000);
        controller->stop();
    }

    // 歌词区的底色、边框、当前行和字体都随主题变化。
    void lyrics_follow_theme()
    {
        auto restore = preserve_theme();
        save_theme(app_theme::light);
        const QList<LyricLine> lines{{0, "First line"}, {1000, "Second line"}, {2000, "Third line"}};
        const auto prepare = [&lines](playlist_window& window)
        {
            window.show();
            window.findChild<QPushButton*>("lyricsButton")->click();
            window.resize(900, 740);
            auto* lyrics = window.findChild<lyrics_widget*>();
            lyrics->set_lyrics(lines);
            lyrics->set_current_time(1000);
        };
        playlist_window window;
        prepare(window);
        auto* lyrics = window.findChild<lyrics_widget*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const auto rect_of = [&window](QWidget* widget) { return QRect(widget->mapTo(&window, QPoint()), widget->size()); };
        struct expectation
        {
            const char* name;
            const char* frame;
            const char* border;
            const char* current_line;
        };
        for (const auto& expected : {expectation{"XP 风格", "#ECE9D8", "#7F9DB9", "#DCE8FB"}, expectation{"Mac 风格", "#E8E8E8", "#A5A5A5", "#CFE3FA"}})
        {
            choose_theme(window, expected.name);
            // 与左侧列表同样是四周留白、带边框的白色区域，当前行整行着色并停在中间。
            QTRY_COMPARE(window.grab().toImage().pixelColor(rect_of(lyrics).left() + 3, rect_of(lyrics).center().y()), QColor(expected.current_line));
            QTRY_COMPARE(rect_of(lyrics).bottom(), rect_of(tree).bottom());
            const QRect view = rect_of(lyrics);
            const QImage image = window.grab().toImage();
            QCOMPARE(image.pixelColor(view.left() - 3, view.top() + 40), QColor(expected.frame));
            QCOMPARE(image.pixelColor(view.right() + 4, view.top() + 40), QColor(expected.frame));
            QCOMPARE(image.pixelColor(view.left(), view.top() + 40), QColor(expected.border));
            QCOMPARE(image.pixelColor(view.left() + 3, view.top() + 40), QColor(Qt::white));
            // 切换过来的画面与直接用该主题启动时相同，包括字体。
            playlist_window restarted;
            prepare(restarted);
            QTRY_COMPARE(restarted.findChild<lyrics_widget*>()->grab().toImage(), lyrics->grab().toImage());
            // 盖住列表时与列表完全重合，不露出另一层边框。
            window.resize(540, 740);
            QTRY_COMPARE(rect_of(lyrics), rect_of(tree));
            window.resize(900, 740);
        }
        // 亮色和暗色主题的当前行是圆角色块，不铺到边缘。
        for (const auto& [name, current_line] : {std::pair{"暗色模式", "#1E3348"}, std::pair{"亮色模式", "#E3EEFC"}})
        {
            choose_theme(window, name);
            const auto pixel = [&](int x) { return window.grab().toImage().pixelColor(rect_of(lyrics).left() + x, rect_of(lyrics).center().y()); };
            QTRY_COMPARE(pixel(14), QColor(current_line));
            QVERIFY(pixel(4) != QColor(current_line));
        }
        QCOMPARE(lyrics->font().families(), QApplication::font().families());
    }

    void lyrics_wrapped_repaint()
    {
        lyrics_widget lyrics;
        for (const int width : {190, 253, 358})
        {
            lyrics.resize(width, 640);
            lyrics.set_lyrics({{0, "第 24 行 · 歌词换行显示的测试文本，重绘后行距和居中位置不变"},
                               {6000, "One two three four five six seven eight nine."}});
            const auto initial = lyrics.grab().toImage();
            QCOMPARE(lyrics.grab().toImage(), initial);
        }
    }

    void lyrics_highlight_repaint()
    {
        lyrics_widget lyrics;
        lyrics.resize(220, 480);
        lyrics.set_normal_color(Qt::black);
        lyrics.set_active_color(Qt::blue);
        lyrics.set_lyrics({{0, "第一行歌词需要折行显示，回退后应当恢复原来的颜色"}, {6000, "下一行"}});
        lyrics.set_current_time(300);
        lyrics.show();
        QVERIFY(QTest::qWaitForWindowExposed(&lyrics));
        QTest::qWait(500);

        paint_recorder recorder;
        lyrics.installEventFilter(&recorder);
        const QImage start = lyrics.grab().toImage();
        QImage previous = start;
        for (const auto time : {4800, 300})
        {
            recorder.painted = {};
            lyrics.set_current_time(time);
            QTRY_VERIFY(!recorder.painted.isEmpty());
            const auto painted = recorder.painted;
            QVERIFY(!painted.contains(QPoint(10, 10)));
            const QImage frame = lyrics.grab().toImage();
            QCOMPARE(frame == start, time == 300);
            for (int y = 0; y < frame.height(); ++y)
            {
                for (int x = 0; x < frame.width(); ++x)
                {
                    if (frame.pixel(x, y) == previous.pixel(x, y)) continue;
                    const auto ratio = frame.devicePixelRatio();
                    QVERIFY(painted.contains(QPoint(qFloor(x / ratio), qFloor(y / ratio))));
                }
            }
            previous = frame;
        }
    }

    void lyrics_manual_scroll()
    {
        lyrics_widget lyrics;
        lyrics.resize(300, 400);
        lyrics.show();
        QVERIFY(QTest::qWaitForWindowExposed(&lyrics));
        QList<LyricLine> lines;
        for (int i = 0; i < 30; ++i) lines.append({i * 1000, QString("第%1行").arg(i)});
        lyrics.set_lyrics(lines);
        lyrics.set_current_time(0);
        QSignalSpy clicked(&lyrics, &lyrics_widget::line_clicked);
        const auto line_at_center = [&]
        {
            clicked.clear();
            QTest::mouseClick(&lyrics, Qt::LeftButton, Qt::NoModifier, lyrics.rect().center());
            return clicked.isEmpty() ? qint64(-1) : clicked.last().first().toLongLong();
        };
        QTRY_COMPARE_WITH_TIMEOUT(line_at_center(), qint64(0), 2000);

        const auto scroll = [&](int delta)
        {
            const auto center = lyrics.rect().center();
            QWheelEvent wheel(QPointF(center), QPointF(lyrics.mapToGlobal(center)), {}, QPoint(0, delta), Qt::NoButton,
                              Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(&lyrics, &wheel);
        };
        scroll(-480);

        // 手动滚动后的短时间内，换行不应把视图拉回当前行；之后自动回到当前行。
        lyrics.set_current_time(20000);
        QCoreApplication::processEvents();
        const QImage held = lyrics.grab().toImage();
        QTest::qWait(1000);
        QCOMPARE(lyrics.grab().toImage(), held);
        QTRY_VERIFY_WITH_TIMEOUT(lyrics.grab().toImage() != held, 4000);
        QTRY_COMPARE_WITH_TIMEOUT(line_at_center(), qint64(20000), 3000);

        lyrics.resize(180, 400);
        scroll(-12000);
        QCOMPARE(line_at_center(), qint64(29000));

        for (int i = 30; i < 300; ++i) lines.append({i * 1000, QString("第%1行 宽度改变后会自动折行").arg(i)});
        lyrics.set_lyrics(lines);
        lyrics.set_current_time(299000);
        QTRY_COMPARE_WITH_TIMEOUT(line_at_center(), qint64(299000), 2000);
        lyrics.resize(420, 400);
        QTRY_COMPARE_WITH_TIMEOUT(line_at_center(), qint64(299000), 2000);

        const QStringList mixed{"宽度改变后会自动折行 mixed text 123", "一行 文字\n译文", "　\n", "i…    ☀🙂🧒", "co\u00adoperate"};
        for (int i = 0; i < lines.size(); ++i) lines[i].text = mixed[i % mixed.size()];
        const auto at_offset = [&](int width) {
            lyrics.resize(width, 400);
            scroll(100000);
            scroll(-12000);
            return lyrics.grab().toImage();
        };
        for (bool italic : {false, true})
        {
            auto font = lyrics.font();
            font.setItalic(italic);
            lyrics.setFont(font);
            lyrics.set_lyrics(lines);
            lyrics.set_current_time(299000);
            at_offset(420);
            at_offset(308);
            const auto resized = at_offset(287);
            lyrics.set_lyrics(lines);
            lyrics.set_current_time(299000);
            QCOMPARE(resized, at_offset(287));
        }
    }

    void title_marquee()
    {
        QWidget host;
        auto* label = new scrolling_text_label(&host);
        const QString text("abcdefghijkl");
        const int text_width = QFontMetrics(label->font()).horizontalAdvance(text);
        label->setGeometry(0, 0, text_width - 10, QFontMetrics(label->font()).height() + 4);
        host.resize(label->size());
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        label->setText(text);
        QCoreApplication::processEvents();
        const QImage start = label->grab().toImage();

        // 先停留让用户读到开头，再滚动一圈后停在起点。
        QTest::qWait(800);
        QCOMPARE(label->grab().toImage(), start);
        QTRY_VERIFY_WITH_TIMEOUT(label->grab().toImage() != start, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(label->grab().toImage() == start, 8000);
        QTest::qWait(600);
        QCOMPARE(label->grab().toImage(), start);

        QEnterEvent enter(QPointF(5, 5), QPointF(5, 5), label->mapToGlobal(QPointF(5, 5)));
        QCoreApplication::sendEvent(label, &enter);
        QTRY_VERIFY_WITH_TIMEOUT(label->grab().toImage() != start, 500);
    }

    void slider_drag_preview()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, {tone_}));
        window.show();
        auto* controller = window.findChild<playback_controller*>();
        QSignalSpy progress(controller, &playback_controller::progress_updated);
        QSignalSpy seek(controller, &playback_controller::seek_completed);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_play_requested"));
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        auto* slider = window.findChild<QSlider*>("progressSlider");
        auto* time_label = window.findChild<QLabel*>("timeLabel");

        slider->setSliderDown(true);
        slider->setSliderPosition(7000);
        QCOMPARE(time_label->text(), QString("0:07"));
        const int updates = progress.count();
        QTRY_VERIFY_WITH_TIMEOUT(progress.count() > updates + 1, 1000);
        QCOMPARE(time_label->text(), QString("0:07"));

        slider->setSliderDown(false);
        QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 1, 1000);
        QVERIFY(seek.last().first().toLongLong() >= 7000);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void title_bar_double_click()
    {
        playlist_window window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* title_bar = window.findChild<QWidget*>("appTitleBar");
        QTest::mouseDClick(title_bar, Qt::LeftButton, Qt::NoModifier, QPoint(150, 20));
        QTRY_VERIFY(window.isMaximized());
        QTest::mouseDClick(title_bar, Qt::LeftButton, Qt::NoModifier, QPoint(150, 20));
        QTRY_VERIFY(!window.isMaximized());
    }

    void window_resize_edges()
    {
        playlist_window window;
        window.show();
        auto* frame = window.centralWidget();
        QVERIFY(frame != nullptr);
        const auto handles = frame->findChildren<QWidget*>("windowResizeHandle", Qt::FindDirectChildrenOnly);
        QCOMPARE(handles.size(), 8);
        for (const QSize size : {QSize(540, 740), QSize(850, 530), QSize(340, 400)})
        {
            window.resize(size);
            QTest::qWait(50);
            QCOMPARE(window.size(), size);
            for (auto* handle : handles)
            {
                QVERIFY(handle->isVisible());
                QVERIFY(frame->rect().contains(handle->geometry()));
                QVERIFY(handle->width() > 0 && handle->height() > 0);
            }
        }
        QCOMPARE(handles.first()->geometry().topLeft(), QPoint(0, 0));
        QCOMPARE(handles.last()->geometry().bottomRight(), frame->rect().bottomRight());

        // 最大化和全屏时，边缘不再拦截鼠标或显示缩放指针。
        const auto edge = QPoint(frame->width() - 2, frame->height() / 2);
        QCOMPARE(frame->childAt(edge)->cursor().shape(), Qt::SizeHorCursor);
        window.showMaximized();
        QTRY_VERIFY(window.isMaximized());
        for (auto* handle : handles) QVERIFY(!handle->isVisible());
        window.showFullScreen();
        QTRY_VERIFY(window.isFullScreen());
        for (auto* handle : handles) QVERIFY(!handle->isVisible());
        window.showNormal();
        QTRY_VERIFY(!window.isFullScreen() && !window.isMaximized());
        for (auto* handle : handles) QVERIFY(handle->isVisible());
        QTRY_COMPARE(frame->childAt(frame->width() - 2, frame->height() / 2)->cursor().shape(), Qt::SizeHorCursor);
    }

    void responsive_layout()
    {
        playlist_window window;
        window.show();
        auto* cover = window.findChild<QLabel*>("coverArtLabel");
        auto* slider = window.findChild<QSlider*>("progressSlider");
        for (const QSize size : {QSize(540, 740), QSize(360, 480), QSize(340, 400)})
        {
            window.resize(size);
            QTest::qWait(80);
            const QRect image(cover->mapTo(&window, QPoint()), cover->size());
            const QRect progress(slider->mapTo(&window, QPoint()), slider->size());
            QVERIFY(progress.left() > image.right());
            QVERIFY(progress.bottom() <= image.bottom());
            QVERIFY(window.rect().contains(image));
            QVERIFY(window.rect().contains(progress));
        }
    }

    void controls_centered()
    {
        playlist_window window;
        window.show();
        auto* player = window.findChild<player_window*>();
        auto* play = window.findChild<QPushButton*>("playPauseButton");
        auto* stop = window.findChild<QPushButton*>("stopButton");
        auto* volume = window.findChild<volume_meter*>();
        const auto rect_of = [player](QWidget* widget) { return QRect(widget->mapTo(player, QPoint()), widget->size()); };
        QHash<bool, int> stop_distance;
        for (const int width : {340, 341, 400, 521, 522, 523, 540, 900, 1401})
        {
            window.resize(width, 600);
            QTest::qWait(30);
            const QRect play_rect = rect_of(play);
            const bool compact = player->property("compact").toBool();
            if (compact)
            {
                const double offset = play_rect.left() + play_rect.width() / 2.0 - player->width() / 2.0;
                QVERIFY2(std::abs(offset) <= 1, qPrintable(QString("width %1 offset %2").arg(width).arg(offset)));
            }
            else
            {
                // 按钮在封面右侧、进度条下方，不额外占用高度。
                const QRect cover = rect_of(player->findChild<QLabel*>("coverArtLabel"));
                const QRect slider = rect_of(player->findChild<QSlider*>("progressSlider"));
                QVERIFY(play_rect.left() > cover.right());
                QVERIFY(play_rect.top() > slider.bottom());
                QVERIFY(play_rect.bottom() <= cover.bottom());
            }

            // 按钮和音量条从左到右排列，互不重叠，也不超出播放区。
            int right = -1;
            for (auto* widget : player->findChild<QWidget*>("controlsContainer")->findChildren<QWidget*>())
            {
                const QRect rect = rect_of(widget);
                QVERIFY2(rect.left() > right, qPrintable(QString::number(width)));
                right = rect.right();
            }
            QVERIFY(right < player->width());
            QVERIFY(player->width() - right <= 8);

            // 按钮间距不随窗口宽度变化，只区分紧凑和普通两种。
            const int distance = rect_of(stop).left() - play_rect.right();
            QCOMPARE(stop_distance.value(compact, distance), distance);
            stop_distance.insert(compact, distance);
            QCOMPARE(volume->width() >= 80, !compact);
        }
        QCOMPARE(stop_distance.size(), 2);
    }

    void volume_mute()
    {
        app_settings settings;
        settings.setValue("playback/volume", 60);
        const auto icon_of = [](QPushButton* button) { return button->icon().pixmap(18, 18).toImage(); };
        {
            playlist_window window;
            window.show();
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            auto* button = window.findChild<QPushButton*>("volumeButton");
            auto* volume = window.findChild<volume_meter*>();
            QSignalSpy started(window.findChild<playback_controller*>(), &playback_controller::playback_started);
            QCOMPARE(button->toolTip(), QString("静音"));
            QCOMPARE(button->accessibleName(), QString("静音"));
            const QImage audible = icon_of(button);
            button->click();
            QCOMPARE(volume->value(), 0);
            QCOMPARE(button->toolTip(), QString("取消静音"));
            QCOMPARE(button->accessibleName(), QString("取消静音"));
            QVERIFY(icon_of(button) != audible);
            // 焦点在按钮上时，空格切换静音而不是播放。
            QVERIFY((button->focusPolicy() & Qt::TabFocus) != 0);
            button->setFocus();
            QTest::keyClick(button, Qt::Key_Space);
            QCOMPARE(volume->value(), 60);
            QCOMPARE(button->toolTip(), QString("静音"));
            QCOMPARE(icon_of(button), audible);
            QCOMPARE(started.count(), 0);

            // 静音时拖动音量条即取消静音。
            button->click();
            const int middle = volume->height() / 2;
            QTest::mouseClick(volume, Qt::LeftButton, Qt::NoModifier, QPoint(volume->width() / 2, middle));
            QCOMPARE(volume->value(), 50);
            QCOMPARE(button->toolTip(), QString("静音"));

            // 拖到 0 也是静音，恢复的是拖动前的音量，而不是途中的值。
            QTest::mousePress(volume, Qt::LeftButton, Qt::NoModifier, QPoint(volume->width() / 2, middle));
            for (const int x : {volume->width() / 4, 2, 0})
            {
                QMouseEvent move(QEvent::MouseMove, QPointF(x, middle), volume->mapToGlobal(QPointF(x, middle)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(volume, &move);
            }
            QTest::mouseRelease(volume, Qt::LeftButton, Qt::NoModifier, QPoint(0, middle));
            QCOMPARE(volume->value(), 0);
            QCOMPARE(button->toolTip(), QString("取消静音"));
        }
        {
            // 静音状态下重启后仍可恢复。
            playlist_window window;
            auto* button = window.findChild<QPushButton*>("volumeButton");
            QCOMPARE(window.findChild<volume_meter*>()->value(), 0);
            QCOMPARE(button->toolTip(), QString("取消静音"));
            button->click();
            QCOMPARE(window.findChild<volume_meter*>()->value(), 50);
        }
        // 没有保存过非零音量时恢复到默认值。
        settings.setValue("playback/volume", 0);
        settings.remove("playback/unmutedVolume");
        playlist_window window;
        window.findChild<QPushButton*>("volumeButton")->click();
        QCOMPARE(window.findChild<volume_meter*>()->value(), 80);
    }

    void playback_error_notice()
    {
        const QString path = temp_.filePath("error-tags.flac");
        encode({"-i", tone_, "-t", "2", "-metadata", "title=Hyperballad", "-metadata", "artist=Bjork", "-metadata", "album=Post", path});
        playlist_window window;
        window.resize(340, 400);
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, {path}));
        auto* controller = window.findChild<playback_controller*>();
        auto* title = window.findChild<QLabel*>("trackTitleLabel");
        auto* artist = window.findChild<QLabel*>("artistLabel");
        auto* slider = window.findChild<QSlider*>("progressSlider");
        auto* play = window.findChild<QPushButton*>("playPauseButton");
        const auto play_icon = [play] { return play->icon().pixmap(24, 24).toImage(); };
        const QImage idle_icon = play_icon();
        window.findChild<player_window*>()->set_playback_mode(playback_mode::Sequential);
        auto* song = window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0)->child(0);
        const auto play_song = [&]
        {
            QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, song), Q_ARG(int, 0));
        };

        play_song();
        QTRY_COMPARE_WITH_TIMEOUT(artist->text(), QString("Bjork"), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(controller->is_media_loaded(), 3000);
        QVERIFY(play_icon() != idle_icon);
        const QColor normal_color = artist->palette().color(QPalette::WindowText);
        QTest::qWait(50);
        const int slider_top = slider->mapTo(&window, QPoint()).y();

        // 音频设备打不开：保留歌名，只显示简短中文，英文细节放在提示里。
        QSignalSpy errors(controller, &playback_controller::playback_error);
        const QByteArray driver = qgetenv("SDL_AUDIODRIVER");
        {
            qputenv("SDL_AUDIODRIVER", "no-such-driver");
            DEFER(qputenv("SDL_AUDIODRIVER", driver));
            play_song();
            QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 3000);
        }
        QCOMPARE(title->text(), QString("Hyperballad"));
        QCOMPARE(artist->text(), QString("打开音频设备失败"));
        QVERIFY(!errors.first().at(1).toString().isEmpty());
        QVERIFY(artist->toolTip().contains(errors.first().at(1).toString()));
        QVERIFY(artist->palette().color(QPalette::WindowText) != normal_color);
        // 顺序播放的最后一首失败后不再有下一首，按钮应回到可播放状态。
        QTest::qWait(350);
        QVERIFY(!controller->is_media_loaded());
        QCOMPARE(play_icon(), idle_icon);
        QCOMPARE(slider->mapTo(&window, QPoint()).y(), slider_top);

        // 重新播放后清除提示。
        play->click();
        QTRY_COMPARE_WITH_TIMEOUT(artist->text(), QString("Bjork"), 3000);
        QCOMPARE(artist->palette().color(QPalette::WindowText), normal_color);

        // 文件丢失时显示的是这首歌的文件名，停止后清除提示。
        controller->stop();
        QVERIFY(QTest::qWaitFor([&] { return QFile::rename(path, path + ".away"); }, 3000));
        play_song();
        QCOMPARE(title->text(), QString("error-tags"));
        QCOMPARE(artist->text(), QString("音乐文件不存在或无法访问"));
        QCOMPARE(play_icon(), idle_icon);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
        QCOMPARE(artist->palette().color(QPalette::WindowText), normal_color);
        QVERIFY(!artist->text().contains("无法访问"));
        QTest::qWait(250);
    }

    void indexed_search_blocks()
    {
        {
            database_manager database;
            QVERIFY(database.initialize());
            QSqlQuery query;
            QVERIFY(query.exec("DROP TABLE SearchBlocks"));
            for (auto name : {"SearchBlockInsert", "SearchBlockDelete", "SearchBlockUpdate"})
                QVERIFY(query.exec(QString("DROP TRIGGER %1").arg(name)));
            QVERIFY(query.exec("CREATE TABLE SearchGeneration(id INTEGER PRIMARY KEY,token BLOB NOT NULL)"));
            QVERIFY(query.exec("INSERT INTO SearchGeneration VALUES(1,randomblob(16))"));
            for (auto event : {"Insert", "Delete", "Update"})
                QVERIFY(query.exec(QString("CREATE TRIGGER Search%1 AFTER %1 ON Songs BEGIN "
                                           "UPDATE SearchGeneration SET token=randomblob(16); END").arg(event)));
            QVERIFY(query.exec("INSERT INTO Songs(song_id,file_path,file_name,title) VALUES "
                               "(-1,'/negative','负.wav',NULL),(0,'/zero','零.wav',' A&amp;B '),"
                               "(2,'/two','二.wav','&lt;二&gt;'),(9223372036854775807,'/end','末.wav','终点')"));
        }
        write_file(data_file("music_library.db.search-v1"), "obsolete");
        database_manager database;
        QVERIFY(database.initialize());
        QSqlQuery query;
        QThreadPool writer;
        const auto load = [&](const track_search* previous = nullptr)
        {
            const auto result = track_search::read(QSqlDatabase::database(), &writer, previous);
            writer.waitForDone();
            return result;
        };
        const auto before = load();
        QVERIFY(before);
        QCOMPARE(before->text(-1), u"负.wav");
        QCOMPARE(before->text(0), u"零.wav\n A&B");
        QVERIFY(before->text(1).isEmpty());
        QCOMPARE(before->text(2), u"二.wav\n<二>");
        QCOMPARE(before->text(std::numeric_limits<track_id>::max()), u"末.wav\n终点");
        QVERIFY(query.exec("UPDATE Songs SET song_id=2050 WHERE song_id=2"));
        QVERIFY(query.exec("DELETE FROM Songs WHERE song_id=-1"));
        QVERIFY(query.exec("INSERT INTO Songs(song_id,file_path,file_name) VALUES(1,'/one','一.wav')"));
        const auto after = load(before.get());
        QVERIFY(after);
        QVERIFY(after->text(-1).isEmpty());
        QVERIFY(after->text(2).isEmpty());
        QCOMPARE(after->text(1), u"一.wav");
        QCOMPARE(after->text(2050), u"二.wav\n<二>");
        QCOMPARE(before->text(2), u"二.wav\n<二>");
        QVERIFY(query.exec("WITH RECURSIVE numbers(i) AS (SELECT 3 UNION ALL SELECT i+1 FROM numbers WHERE i<4100) "
                           "INSERT INTO Songs(song_id,file_path,file_name) SELECT i*1024,'/temp/'||i,'test.wav' FROM numbers"));
        QVERIFY(query.exec("DELETE FROM Songs WHERE file_path LIKE '/temp/%'"));
        QVERIFY(query.exec("UPDATE Songs SET song_id=4097 WHERE song_id=2050"));
        QVERIFY(query.exec("SELECT count(*) FROM SearchBlocks"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 3);
        query.finish();
        const auto compact = load(after.get());
        QVERIFY(compact);
        QVERIFY(compact->text(2050).isEmpty());
        QCOMPARE(compact->text(4097), u"二.wav\n<二>");
        QVERIFY(query.exec("DROP TRIGGER SearchBlockUpdate"));
        QVERIFY(query.exec("UPDATE Songs SET title='新标题' WHERE song_id=0"));
        QVERIFY(query.exec("PRAGMA query_only=ON"));
        const auto fallback = load();
        QVERIFY(fallback);
        QCOMPARE(fallback->text(0), u"零.wav\n新标题");
    }

    void indexed_playlist()
    {
        {
            playlist_manager source;
            QCOMPARE(source.initialize_and_load(), library_load_result::loaded);
            const auto id = source.get_all_playlists().first().id;
            QSqlQuery q;
            QVERIFY(q.exec("WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<4100) "
                           "INSERT INTO Songs(song_id,file_path,file_name,title,artist,album,duration_ms) "
                           "SELECT i,'/bench/'||i||'.wav',i||'.wav','音乐 '||i,'歌手',"
                           "CASE WHEN i=4100 THEN 'A&amp;B' ELSE '' END,36000000 FROM ids"));
            QVERIFY(q.exec(QString("INSERT INTO PlaylistSongs SELECT %1,song_id,2*song_id FROM Songs").arg(id)));
        }
        const auto check_search = [](const QString& term, const QString& expected)
        {
            playlist_window window;
            window.show();
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            auto* list = tree->topLevelItem(0);
            window.findChild<QPushButton*>("searchButton")->click();
            window.findChild<QLineEdit*>("songSearchEdit")->setText(term);
            const auto root = tree->playlists()->index_of(list);
            QTRY_COMPARE(tree->model()->rowCount(root), 1);
            QCOMPARE(tree->model()->index(0, 0, root).data().toString(), expected);
        };
        check_search("a&b", "音乐 4100");
        QFile cache(data_file("music_library.db.search-v2/4"));
        QFile unchanged(data_file("music_library.db.search-v2/0"));
        QVERIFY(unchanged.open(QIODevice::ReadWrite));
        QVERIFY(cache.size() > 0);
        QVERIFY(cache.open(QIODevice::ReadWrite));
        const auto stamp = QDateTime::fromSecsSinceEpoch(1600000000);
        QVERIFY(unchanged.setFileTime(stamp, QFileDevice::FileModificationTime));
        unchanged.close();
        QVERIFY(cache.setFileTime(stamp, QFileDevice::FileModificationTime));
        cache.close();
        check_search("A&B", "音乐 4100");
        QCOMPARE(QFileInfo(cache).lastModified(), stamp);
        run_on_database("UPDATE Songs SET album='新专辑' WHERE song_id=4100");
        check_search("新专辑", "音乐 4100");
        run_on_database("UPDATE Songs SET album='A&amp;B' WHERE song_id=4100");
        check_search("A&b", "音乐 4100");
        const auto saved = read_file(cache.fileName());
        auto corrupted = saved;
        corrupted.back() ^= 1;
        write_file(cache.fileName(), corrupted);
        check_search("A&B", "音乐 4100");
        QCOMPARE(read_file(cache.fileName()), saved);
        write_file(cache.fileName(), "truncated");
        check_search("A&B", "音乐 4100");
        QVERIFY(cache.size() > 9);
        QCOMPARE(QFileInfo(unchanged).lastModified(), stamp);

        playlist_window window;
        window.show();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* search = window.findChild<QLineEdit*>("songSearchEdit");
        auto* manager = window.findChild<playlist_manager*>();
        auto* list = tree->topLevelItem(0);
        const auto id = list->data(0, Qt::UserRole).toLongLong();
        QCOMPARE(list->childCount(), 4100);
        window.findChild<QPushButton*>("searchButton")->click();
        const auto count = [&] { return tree->model()->rowCount(tree->playlists()->index_of(list)); };
        search->setText("音乐");
        search->setText("A&B");
        QTRY_COMPARE(count(), 1);
        QCOMPARE(list->child(4099)->text(0), QString("音乐 4100"));
        QCOMPARE(list->child(4099)->text(1), QString("10:00:00"));
        auto* kept = list->child(4099);
        kept->setSelected(true);
        QPersistentModelIndex retained(tree->playlists()->index_of(kept));
        QVERIFY(manager->remove_songs_from_playlist(id, {1, 10}));
        QCOMPARE(retained.data().toString(), QString("音乐 4100"));
        QVERIFY(list->child(4097)->isSelected());
        emit manager->songs_scanned({{"/bench/5.wav", {100000, "其他", {}, {}}}});
        QVERIFY(list->isHidden() || count() == 1);
        QTRY_VERIFY(!list->isHidden() && count() == 1);
        QCOMPARE(list->childCount(), 4098);
        emit manager->paths_changed({{"/unrelated/old.wav", "/unrelated/new.wav"}}, {});
        QVERIFY(!list->isHidden());
        QCOMPARE(count(), 1);
        QCOMPARE(tree->playlists()->find_song(list, "/bench/4100.wav"), list->child(4097));
        search->clear();
        QCOMPARE(count(), 4098);
        QCOMPARE(list->child(1)->text(0), QString("音乐 3"));
        QVERIFY(manager->add_songs_to_playlist(id, {"/bench/2.wav", "/bench/1.wav"}));
        QCOMPARE(list->childCount(), 4099);
        QVERIFY(list->child(4097)->isSelected());
        for (int i = 0; i < 4096; i += 23) QVERIFY(!list->child(i)->text(0).isEmpty());
        QCOMPARE(list->child(4098)->text(0), QString("音乐 2"));
        QCOMPARE(list->child(4098)->text(0), QString("音乐 2"));
        search->setText("音乐 4100");
        search->clear();
        QCoreApplication::processEvents();
        QCOMPARE(count(), 4099);

        auto* hidden = list->child(1);
        tree->setCurrentItem(hidden);
        kept->setSelected(true);
        kept->set_playing(true);
        search->setText("音乐 4");
        QTRY_VERIFY(hidden->isHidden() && !kept->isHidden());
        const QPersistentModelIndex survivor(tree->playlists()->index_of(kept));
        auto* removed = tree->playlists()->find_song(list, "/bench/40.wav");
        const QPersistentModelIndex discarded(tree->playlists()->index_of(removed));
        QVERIFY(discarded.isValid());
        const int visible = count();
        QList<qint64> ids{42, 1, 40};
        for (int i = 100; i < 170; ++i) ids.append(i);
        QVERIFY(manager->remove_playlist_links(id, ids));
        QCOMPARE(count(), visible - 2);
        QVERIFY(!discarded.isValid());
        QCOMPARE(survivor.data().toString(), QString("音乐 4100"));
        QVERIFY(kept->isSelected());
        QVERIFY(kept->data(0, kPlayingRole).toBool());
        search->clear();
        QCOMPARE(list->childCount(), 4026);
        QCOMPARE(list->child(0), hidden);
        QVERIFY(hidden->isSelected());
        QCOMPARE(tree->currentItem(), hidden);
        QCOMPARE(list->indexOfChild(kept), 4024);
        QVERIFY(manager->add_songs_to_playlist(id, {"/bench/40.wav"}));
        QCOMPARE(list->child(4026)->text(0), QString("音乐 40"));
        QVERIFY(!list->child(4026)->data(0, kPlayingRole).toBool());
        QVERIFY(!list->child(4026)->isSelected());
        QCOMPARE(tree->playlists()->find_song(list, "/bench/40.wav"), list->child(4026));
        QVERIFY(!tree->playlists()->find_song(list, "/bench/42.wav"));
        QCOMPARE(tree->playlists()->find_song(list, "/bench/4100.wav"), kept);
        emit manager->songs_scanned({{"/bench/40.wav", {1000, "重新添加", {}, {}, 40}},
                                     {"/bench/4100.wav", {2000, "位置改变", {}, {}, 4100}}});
        QCOMPARE(list->child(4026)->text(0), QString("重新添加"));
        QCOMPARE(kept->text(0), QString("位置改变"));
    }

    void large_playlist_ui()
    {
        const auto old_style = qApp->styleSheet();
        DEFER(qApp->setStyleSheet(old_style));
        QFile style(":/style/stylesheet.qss");
        QVERIFY(style.open(QFile::ReadOnly));
        qApp->setStyleSheet(style.readAll());
        const QString short_file = temp_.filePath("list-short.wav");
        encode({"-i", tone_, "-t", "0.02", short_file});
        const QByteArray sample = read_file(short_file);
        QVERIFY(!sample.isEmpty());
        QStringList paths;
        for (int i = 0; i < 1200; ++i)
        {
            const auto path = temp_.filePath(QString("列表歌曲-%1.wav").arg(i));
            write_file(path, sample);
            paths.append(path);
        }
        playlist_window window;
        window.show();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* manager = window.findChild<playlist_manager*>();
        const auto id = manager->get_all_playlists().first().id;
        const int children = tree->viewport()->findChildren<QWidget*>().count();
        QElapsedTimer timer;
        timer.start();
        QVERIFY(manager->add_songs_to_playlist(id, paths));
        const auto import_ms = timer.elapsed();
        auto* group = tree->topLevelItem(0);
        QCOMPARE(group->childCount(), 1200);
        group->setExpanded(true);
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 5000);
        const auto total_ms = timer.elapsed();
        qint64 max_interaction_ms = 0;
        for (int i = 0; i < 30; ++i)
        {
            timer.restart();
            tree->setCurrentItem(group->child((i * 41) % 1200));
            tree->scrollToItem(tree->currentItem());
            tree->viewport()->repaint();
            QCoreApplication::processEvents();
            max_interaction_ms = qMax(max_interaction_ms, timer.elapsed());
        }
        QCOMPARE(tree->viewport()->findChildren<QWidget*>().count(), children);
        QCOMPARE(group->child(0)->data(0, Qt::UserRole).toString(), paths.first());
        QCOMPARE(group->child(0)->text(0), QString("列表歌曲-0"));
        qInfo() << "1200首：导入同步(ms)" << import_ms << "含扫描(ms)" << total_ms
                << "最大选择滚动重绘(ms)" << max_interaction_ms << "逐行QWidget新增" << 0;
    }

    void svg_library_actions()
    {
        playlist_window window;
        window.show();
        auto* add_button = window.findChild<QPushButton*>("addMusicButton");
        QVERIFY(add_button != nullptr);
        QVERIFY(add_button->text().isEmpty());
        QVERIFY(add_button->toolTip().isEmpty());
        QVERIFY(!add_button->icon().isNull());
        QVERIFY(!add_button->accessibleName().isEmpty());
        QCOMPARE(click_add_button(window, {"添加文件"}, tone_), QList<QStringList>({{"添加文件", "添加文件夹"}}));
        auto* manager = window.findChild<playlist_manager*>();
        QCOMPARE(manager->get_playlist_by_id(manager->get_all_playlists().first().id).songs.size(), 1);
    }

    void add_button_target_menu()
    {
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("目标"));
        const qint64 first_id = manager->get_all_playlists().first().id;
        const qint64 target_id = manager->get_all_playlists().last().id;
        QVERIFY(manager->rename_playlist(target_id, "目标 [2026]"));
        const auto menus = click_add_button(window, {"添加文件", "目标 [2026]"}, tone_);
        QCOMPARE(menus, QList<QStringList>({{"添加文件", "添加文件夹"}, {"默认列表", "目标 [2026]"}}));
        QCOMPARE(manager->get_playlist_by_id(target_id).songs.size(), 1);
        QCOMPARE(manager->get_playlist_by_id(first_id).songs.size(), 0);
    }

    void add_folder()
    {
        QDir root(temp_.filePath("add-folder"));
        QVERIFY(root.mkpath("disc 10"));
        QVERIFY(root.mkpath("disc 2"));
        const QString first = root.filePath("disc 2/a.wav");
        const QString second = root.filePath("disc 10/a.wav");
        const QString top = root.filePath("b.WAV");
        QVERIFY(QFile::copy(tone_, first));
        QVERIFY(QFile::copy(tone_, second));
        QVERIFY(QFile::copy(tone_, top));
        QFile note(root.filePath("cover.txt"));
        QVERIFY(note.open(QFile::WriteOnly));
        note.close();

        // Qt 6.2 的 QCollator 在 C 区域设置下忽略数字顺序，按用户常见的中文环境测试。
        const QLocale old_locale;
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
        DEFER(QLocale::setDefault(old_locale));
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        click_add_button(window, {"添加文件夹"}, root.absolutePath());
        QTRY_COMPARE(manager->get_playlist_by_id(id).songs.size(), 3);
        QStringList added;
        for (const auto& song : manager->get_playlist_by_id(id).songs) added.append(song.file_path);
        // 递归包含子文件夹，按自然顺序排列，忽略非音频文件。
        QCOMPARE(added, QStringList({top, first, second}));

        const QString library_only = temp_.filePath("add-folder-library");
        QVERIFY(QDir().mkpath(library_only + "/sub"));
        QVERIFY(QFile::copy(tone_, library_only + "/sub/c.wav"));
        window.findChild<QPushButton*>("libraryTabButton")->click();
        click_add_button(window, {"添加文件夹"}, library_only);
        QTRY_VERIFY(playlist_catalog::song_id(library_only + "/sub/c.wav").has_value());
        QCOMPARE(manager->get_playlist_by_id(id).songs.size(), 3);
    }

    void lyrics_icon_states()
    {
        playlist_window window;
        window.show();
        auto* button = window.findChild<QPushButton*>("lyricsButton");
        auto* panel = window.findChild<QWidget*>("lyricsPanel");
        auto* lyrics = window.findChild<lyrics_widget*>();
        auto* controller = window.findChild<playback_controller*>();
        QVERIFY(button != nullptr);
        QVERIFY(panel != nullptr);
        QVERIFY(lyrics != nullptr);
        QVERIFY(controller != nullptr);

        const QImage unavailable_icon = QIcon(":/icons/lyrics-unavailable.svg").pixmap(20, 20).toImage();
        const QImage visible_icon = QIcon(":/icons/lyrics-active.svg").pixmap(20, 20).toImage();
        const QImage hidden_icon = QIcon(":/icons/lyrics.svg").pixmap(20, 20).toImage();
        QVERIFY(!unavailable_icon.isNull());
        QVERIFY(!visible_icon.isNull());
        QVERIFY(!hidden_icon.isNull());
        QVERIFY(unavailable_icon != visible_icon);
        QVERIFY(unavailable_icon != hidden_icon);
        QVERIFY(visible_icon != hidden_icon);

        const auto expect_icon = [button](const QImage& expected, const QString& label, const QString& tip)
        {
            QCOMPARE(button->icon().pixmap(20, 20).toImage(), expected);
            QCOMPARE(button->accessibleName(), label);
            QCOMPARE(button->toolTip(), tip);
            QVERIFY(!button->isCheckable());
            QVERIFY(!button->isChecked());
        };

        expect_icon(unavailable_icon, "无歌词", "当前歌曲没有歌词，点击显示歌词");
        button->click();
        QVERIFY(panel->isVisible());
        expect_icon(unavailable_icon, "无歌词", "当前歌曲没有歌词，点击隐藏歌词");

        QList<LyricLine> lines{{0, "第一句"}, {2000, "第二句"}};
        QVERIFY(QMetaObject::invokeMethod(controller, "lyrics_updated", Q_ARG(QList<LyricLine>, lines)));
        QVERIFY(lyrics->has_lyrics());
        expect_icon(visible_icon, "隐藏歌词", "隐藏歌词");

        button->click();
        QTRY_VERIFY(!panel->isVisible());
        expect_icon(hidden_icon, "显示歌词", "显示歌词");

        lines.clear();
        QVERIFY(QMetaObject::invokeMethod(controller, "lyrics_updated", Q_ARG(QList<LyricLine>, lines)));
        QVERIFY(!lyrics->has_lyrics());
        expect_icon(unavailable_icon, "无歌词", "当前歌曲没有歌词，点击显示歌词");

        lines.append({0, "重新有歌词"});
        QVERIFY(QMetaObject::invokeMethod(controller, "lyrics_updated", Q_ARG(QList<LyricLine>, lines)));
        expect_icon(hidden_icon, "显示歌词", "显示歌词");

        button->click();
        QVERIFY(panel->isVisible());
        expect_icon(visible_icon, "隐藏歌词", "隐藏歌词");
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
        QVERIFY(!lyrics->has_lyrics());
        expect_icon(unavailable_icon, "无歌词", "当前歌曲没有歌词，点击隐藏歌词");
    }

    void lyrics_popout()
    {
        playlist_window window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* panel = window.findChild<QWidget*>("lyricsPanel");
        auto* button = window.findChild<QPushButton*>("lyricsButton");
        auto* page = window.findChild<QWidget*>("playbackPage");
        auto* body = window.findChild<QWidget*>("playerBody");
        QVERIFY(panel != nullptr && button != nullptr && page != nullptr && body != nullptr);
        QVERIFY(!panel->isWindow());
        QCOMPARE(panel->parentWidget(), body);
        const QRect screen = window.screen()->availableGeometry();
        const auto page_rect = [&] { return QRect(page->mapTo(&window, QPoint()), page->size()); };
        const auto panel_rect = [&] { return QRect(panel->mapTo(&window, QPoint()), panel->size()); };

        // 有空间时窗口向右加宽，主界面位置和宽度不变。
        window.setGeometry(screen.left() + 10, screen.top() + 10, 400, qMin(500, screen.height() - 20));
        QTest::qWait(50);
        const QRect normal = window.geometry();
        const QRect page_before = page_rect();
        button->click();
        QVERIFY(panel->isVisible());
        QVERIFY(panel->width() >= 300);
        QTRY_COMPARE(window.geometry(), normal.adjusted(0, 0, panel->width(), 0));
        QTRY_COMPARE(page_rect(), page_before);
        QCOMPARE(panel_rect().left(), page_before.right() + 1);
        QVERIFY(window.rect().contains(panel_rect()));
        button->click();
        QTRY_VERIFY(!panel->isVisible());
        QTRY_COMPARE(window.geometry(), normal);
        QTRY_COMPARE(page_rect(), page_before);

        // 右侧空间不足时整体左移，关闭后回到原位。
        const QRect near_edge(screen.right() - 450, normal.top(), 400, normal.height());
        window.setGeometry(near_edge);
        QTest::qWait(50);
        button->click();
        QTRY_COMPARE(window.geometry().right(), screen.right());
        QCOMPARE(window.width(), 400 + panel->width());
        QTRY_COMPARE(page_rect().size(), page_before.size());
        button->click();
        QTRY_COMPARE(window.geometry(), near_edge);

        // 最大化时没有加宽余地，歌词与主界面并排，不盖住右侧的控件。
        window.showMaximized();
        QTRY_VERIFY(window.isMaximized());
        QTest::qWait(50);
        const QSize maximized = window.size();
        const int page_width = page->width();
        button->click();
        QVERIFY(panel->isVisible());
        QTest::qWait(50);
        QCOMPARE(window.size(), maximized);
        QCOMPARE(page->width(), page_width - panel->width());
        QCOMPARE(panel_rect().left(), page_rect().right() + 1);
        QCOMPARE(panel_rect().right(), QRect(body->mapTo(&window, QPoint()), body->size()).right());
        QVERIFY(window.rect().contains(panel_rect()));
        button->click();
        QTRY_VERIFY(!panel->isVisible());
        QCOMPARE(window.size(), maximized);
        QCOMPARE(page->width(), page_width);
    }

    // 打开歌词后把窗口缩窄，歌词只盖住列表区域，播放控制和歌词按钮仍可用。
    void window_size_restored()
    {
        const auto reopened = []
        {
            playlist_window window;
            window.show();
            return std::pair(window.size(), window.isMaximized());
        };
        const QSize screen = QGuiApplication::primaryScreen()->availableGeometry().size();
        QCOMPARE(reopened(), std::pair(QSize(540, 740).boundedTo(screen), false));
        {
            playlist_window window;
            window.show();
            window.resize(400, 520);
        }
        QCOMPARE(reopened(), std::pair(QSize(400, 520), false));

        // 为歌词加宽的部分不保留，因为启动时歌词是关闭的。
        {
            playlist_window window;
            window.show();
            window.findChild<QPushButton*>("lyricsButton")->click();
            QTRY_VERIFY(window.width() > 700);
        }
        QCOMPARE(reopened(), std::pair(QSize(400, 520), false));

        // 最大化时退出，下次仍最大化，还原后回到原来的大小。
        {
            playlist_window window;
            window.show();
            window.showMaximized();
            QTRY_VERIFY(window.width() > 700);
        }
        {
            playlist_window window;
            window.show();
            QVERIFY(window.isMaximized());
            window.showNormal();
            QTRY_COMPARE(window.size(), QSize(400, 520));
        }

        // 保存的大小超出屏幕、过小或无效时调整到可用范围。
        app_settings settings;
        for (const auto& [saved, expected] : {std::pair(QVariant(QSize(5000, 5000)), screen),
                                              std::pair(QVariant(QSize(10, 10)), QSize(340, 400)),
                                              std::pair(QVariant("损坏"), QSize(340, 400))})
        {
            settings.setValue("window/size", saved);
            QCOMPARE(reopened().first, expected);
        }
    }

    void lyrics_narrow_window()
    {
        playlist_window window;
        window.resize(340, 480);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* panel = window.findChild<QWidget*>("lyricsPanel");
        auto* button = window.findChild<QPushButton*>("lyricsButton");
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const auto rect_of = [&](QWidget* widget) { return QRect(widget->mapTo(&window, QPoint()), widget->size()); };
        const auto covers_list = [&]
        {
            if (!panel->isVisible() || rect_of(panel) != rect_of(tree)) return false;
            for (auto* control : window.findChild<QWidget*>("playbackPage")->findChildren<QPushButton*>())
            {
                if (control->isVisible() && !tree->isAncestorOf(control) && rect_of(control).intersects(rect_of(panel))) return false;
            }
            return true;
        };
        for (const int width : {340, 540, 697})
        {
            button->click();
            QTRY_VERIFY(rect_of(panel).left() > rect_of(button).right());
            window.resize(width, 480);
            QTRY_VERIFY2(covers_list(), qPrintable(QString::number(width)));
            window.resize(width, 600);
            QTRY_VERIFY2(covers_list(), qPrintable(QString::number(width)));

            // 关闭歌词时保持用户调整后的大小。
            button->click();
            QVERIFY(!panel->isVisible());
            QCOMPARE(window.size(), QSize(width, 600));
            window.resize(340, 480);
        }

        // 搜索和切换列表时，盖住列表的歌词自动关闭。
        const auto cover_list = [&]
        {
            button->click();
            window.resize(400, 480);
            return QTest::qWaitFor(covers_list, 1000);
        };
        QVERIFY(cover_list());
        window.findChild<QPushButton*>("searchButton")->click();
        QVERIFY(!panel->isVisible());
        QVERIFY(window.findChild<QLineEdit*>("songSearchEdit")->isVisible());
        window.resize(340, 480);
        QVERIFY(cover_list());
        window.findChild<QPushButton*>("libraryTabButton")->click();
        QVERIFY(!panel->isVisible());
    }

    // 各主题的边框粗细不同，窗口最窄时打开歌词都能与列表并排，关闭后恢复原来的大小。
    void lyrics_minimum_width_themes()
    {
        auto restore = preserve_theme();
        for (const app_theme theme : {app_theme::light, app_theme::dark, app_theme::xp, app_theme::mac})
        {
            save_theme(theme);
            playlist_window window;
            window.setGeometry(0, 0, 340, 480);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto* panel = window.findChild<QWidget*>("lyricsPanel");
            auto* button = window.findChild<QPushButton*>("lyricsButton");
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            button->click();
            QTRY_VERIFY2(panel->mapTo(&window, QPoint()).x() >= tree->mapTo(&window, QPoint(tree->width(), 0)).x(),
                         qPrintable(QString("theme %1").arg(static_cast<int>(theme))));
            button->click();
            QTRY_COMPARE(window.size(), QSize(340, 480));
        }
    }

    // 屏幕窄到歌词无法与列表并排时，打开歌词不改变窗口的大小和位置。
    void lyrics_small_screen()
    {
        playlist_window window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const QRect screen = window.screen()->availableGeometry();
        QVERIFY(screen.width() < 700);
        auto* panel = window.findChild<QWidget*>("lyricsPanel");
        auto* button = window.findChild<QPushButton*>("lyricsButton");
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        for (const int left : {0, screen.width() - 200})
        {
            window.setGeometry(left, 0, 400, 450);
            QTest::qWait(30);
            const QRect before = window.geometry();
            button->click();
            QTRY_COMPARE(panel->mapTo(&window, QPoint()), tree->mapTo(&window, QPoint()));
            QCOMPARE(window.geometry(), before);
            button->click();
            QVERIFY(!panel->isVisible());
            QCOMPARE(window.geometry(), before);
        }
    }

    // 标签里的换行不会把文字挤出单行，从右向左的文字也靠左显示。
    void track_info_single_line()
    {
        playlist_window window;
        window.show();
        auto* player = window.findChild<player_window*>();
        player->on_metadata_updated({{"title", "歌\n名"}, {"artist", "甲\r\n乙"}, {"album", "专\t辑\n二"}});
        QCOMPARE(window.findChild<QLabel*>("trackTitleLabel")->text(), QString("歌 名"));
        QCOMPARE(window.findChild<QLabel*>("artistLabel")->text(), QString("甲 乙"));
        QCOMPARE(window.findChild<QLabel*>("albumLabel")->text(), QString("专 辑 二"));

        player->on_metadata_updated({{"title", "x"}, {"artist", "שלום"}, {"album", "العربية"}});
        for (const char* name : {"artistLabel", "albumLabel"})
        {
            auto* label = window.findChild<QLabel*>(name);
            const QImage image = label->grab().toImage();
            // 右半边没有文字，即整块颜色相同。
            const QImage right = image.copy(image.width() / 2, 0, image.width() / 2, image.height());
            QImage blank = right;
            blank.fill(right.pixelColor(0, 0));
            QVERIFY2(right == blank, name);
            QVERIFY2(image.copy(0, 0, image.width() / 2, image.height()) != blank, name);
        }
    }

    // 行高由列表自身的宽度决定，打开和关闭歌词后与窗口宽度变化的结果一致。
    void playlist_row_height()
    {
        playlist_window window;
        window.show();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* button = window.findChild<QPushButton*>("lyricsButton");
        const auto expected = [&] { return tree->visualItemRect(tree->topLevelItem(0)).height() == (tree->width() >= 460 ? 40 : 34); };
        for (const int width : {540, 400, 481, 482, 483, 700, 540})
        {
            window.resize(width, 600);
            QTRY_VERIFY2(expected(), qPrintable(QString::number(width)));
            button->click();
            QTRY_VERIFY2(expected(), qPrintable(QString::number(width)));
            window.resize(720, 600);
            QTRY_VERIFY2(expected(), qPrintable(QString::number(width)));
            button->click();
            QTRY_VERIFY2(expected(), qPrintable(QString::number(width)));
        }
    }

    // 列表足够宽时歌手和专辑各占一列，与歌名长短无关；分组标题已有的信息不重复。
    void song_columns()
    {
        QTreeWidget tree;
        tree.setColumnCount(2);
        auto* group = new QTreeWidgetItem(&tree, {"歌名"});
        auto* item = new QTreeWidgetItem(group);
        const auto fill = [&](const QString& title, const QString& artist, const QString& album)
        {
            item->setText(0, title);
            item->setData(0, kArtistRole, artist);
            item->setData(0, kAlbumRole, album);
        };
        const auto row = [&](song_delegate::rows layout, const QTreeWidgetItem* node, int width)
        {
            tree.resize(width, 300);
            const song_delegate delegate(layout);
            QStyleOptionViewItem option;
            option.initFrom(&tree);
            option.widget = &tree;
            option.state = QStyle::State_Enabled;
            option.rect = QRect(0, 0, width - 80, 40);
            QImage image(option.rect.size(), QImage::Format_RGB32);
            image.fill(Qt::white);
            QPainter painter(&image);
            const QModelIndex parent = tree.model()->index(0, 0);
            delegate.paint(&painter, option, node == group ? parent : tree.model()->index(0, 0, parent));
            return image;
        };
        const auto first_difference = [](const QImage& left, const QImage& right)
        {
            for (int x = 0; x < left.width(); ++x)
            {
                for (int y = 0; y < left.height(); ++y)
                {
                    if (left.pixel(x, y) != right.pixel(x, y)) return x;
                }
            }
            return -1;
        };
        // 清空某一项后，画面从哪一列开始不同，即该项的起始位置；没有显示时为 -1。
        const auto left_of = [&](int role, const QString& title, song_delegate::rows layout, int width)
        {
            fill(title, "歌手", "专辑");
            const QImage full = row(layout, item, width);
            item->setData(0, role, QString());
            return first_difference(full, row(layout, item, width));
        };
        using rows = song_delegate::rows;
        const QString long_title = QString("很长的歌名").repeated(40);
        const int artist = left_of(kArtistRole, "歌名", rows::nested_in_playlists, 900);
        const int album = left_of(kAlbumRole, "歌名", rows::nested_in_playlists, 900);
        QVERIFY(artist > 300);
        QVERIFY(album > artist + 100);
        QCOMPARE(left_of(kArtistRole, long_title, rows::nested_in_playlists, 900), artist);
        QCOMPARE(left_of(kAlbumRole, long_title, rows::nested_in_playlists, 900), album);

        QCOMPARE(left_of(kArtistRole, "歌名", rows::nested_in_artists, 900), -1);
        QVERIFY(left_of(kAlbumRole, "歌名", rows::nested_in_artists, 900) > 300);
        QVERIFY(left_of(kArtistRole, "歌名", rows::nested_in_albums, 900) > 300);
        QCOMPARE(left_of(kAlbumRole, "歌名", rows::nested_in_albums, 900), -1);

        // 不够宽时歌手紧跟歌名，不显示专辑。
        const int inline_artist = left_of(kArtistRole, "歌名", rows::nested_in_playlists, kSongColumnsWidth - 1);
        QVERIFY(inline_artist > 0 && inline_artist < 200);
        QCOMPARE(left_of(kAlbumRole, "歌名", rows::nested_in_playlists, kSongColumnsWidth - 1), -1);
        QCOMPARE(left_of(kArtistRole, "歌名", rows::nested_in_artists, kSongColumnsWidth - 1), -1);

        // 分组内的歌曲比分组标题多缩进一段。
        fill("歌名", {}, {});
        const auto text_left = [&](QTreeWidgetItem* node)
        {
            const QImage full = row(rows::nested_in_playlists, node, 600);
            const QString text = node->text(0);
            node->setText(0, {});
            const int left = first_difference(full, row(rows::nested_in_playlists, node, 600));
            node->setText(0, text);
            return left;
        };
        QVERIFY(text_left(item) >= text_left(group) + 8);
    }

    // 最小窗口中，打开搜索框后播放区各行仍不重叠。
    void minimum_window_size()
    {
        playlist_window window;
        window.show();
        window.resize(100, 100);
        QTest::qWait(50);
        QCOMPARE(window.size(), window.minimumSize());
        window.findChild<QPushButton*>("searchButton")->click();
        QTest::qWait(50);
        int bottom = -1;
        for (const char* name : {"trackTitleLabel", "artistLabel", "albumLabel", "progressSlider", "timeLabel", "controlsContainer", "searchButton", "songSearchEdit", "songTreeWidget"})
        {
            auto* widget = window.findChild<QWidget*>(name);
            const QRect rect(widget->mapTo(&window, QPoint()), widget->size());
            QVERIFY2(rect.top() > bottom, name);
            QVERIFY2(window.rect().contains(rect), name);
            bottom = rect.bottom();
        }
        auto* title = window.findChild<QLabel*>("trackTitleLabel");
        QVERIFY(title->height() >= title->fontMetrics().size(Qt::TextSingleLine, "中g").height());
    }

    void playback_state_restore_ui()
    {
        {
            playlist_window window;
            auto* manager = window.findChild<playlist_manager*>();
            const auto id = manager->get_all_playlists().first().id;
            QVERIFY(manager->add_songs_to_playlist(id, {tone_}));
            auto* controller = window.findChild<playback_controller*>();
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            QSignalSpy progress(controller, &playback_controller::progress_updated);
            QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                Q_ARG(playlist_row*, tree->topLevelItem(0)->child(0)), Q_ARG(int, 0)));
            QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
            controller->pause_resume();
            QSignalSpy seek(controller, &playback_controller::seek_finished);
            controller->seek(3000);
            QTRY_VERIFY_WITH_TIMEOUT(!seek.isEmpty(), 1000);
            QVERIFY(seek.last().first().toBool());
            auto* progress_slider = window.findChild<QSlider*>("progressSlider");
            QTRY_VERIFY_WITH_TIMEOUT(progress_slider->value() >= 2900, 1000);
            window.findChild<player_window*>()->set_playback_mode(playback_mode::Shuffle);
            auto* volume = window.findChild<volume_meter*>();
            volume->setValue(50);
            QTest::keyClick(volume, Qt::Key_End);
        }
        app_settings saved;
        const int position = saved.value("playback/positionMs").toInt();
        QVERIFY(position >= 2900);
        playlist_window restored;
        QCOMPARE(restored.findChild<QSlider*>("progressSlider")->value(), position);
        QCOMPARE(restored.findChild<volume_meter*>()->value(), 100);
        QCOMPARE(restored.findChild<QPushButton*>("modeButton")->toolTip(), QString("随机播放"));
        QVERIFY(!restored.findChild<playback_controller*>()->is_media_loaded());
        QCOMPARE(restored.findChild<playlist_view*>("songTreeWidget")->currentItem()->data(0, Qt::UserRole).toString(), tone_);
    }

    void restored_track_info()
    {
        const QString picture = temp_.filePath("restored-cover.jpg");
        QVERIFY(save_picture(picture, Qt::green));
        const QString tagged = temp_.filePath("809.tagged.mp3");
        encode({"-i", tone_, "-i", picture, "-map", "0:a", "-map", "1:v", "-c:v", "copy", "-disposition:v", "attached_pic",
                "-metadata", "title=Hyperballad", "-metadata", "artist=Björk", "-metadata", "album=Post",
                "-metadata", "lyrics=[00:00.50]内嵌歌词", tagged});
        const QString plain = temp_.filePath("810.plain.wav");
        QVERIFY(QFile::copy(tone_, plain));
        {
            playlist_window window;
            auto* manager = window.findChild<playlist_manager*>();
            QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, {tagged}));
            QVERIFY(manager->add_songs_to_library({plain}));
        }
        app_settings saved;
        const auto save = [&saved](const QString& path)
        {
            saved.setValue("playback/filePath", path);
            saved.setValue("playback/positionMs", 3000);
            saved.setValue("playback/durationMs", 12000);
            saved.sync();
        };
        const auto text_of = [](playlist_window& window, const char* name) { return window.findChild<QLabel*>(name)->text(); };
        const auto cover_center = [](playlist_window& window)
        {
            const QImage image = window.findChild<QLabel*>("coverArtLabel")->pixmap().toImage();
            return image.pixelColor(image.width() / 2, image.height() / 2);
        };

        save(tagged);
        {
            playlist_window window;
            auto* controller = window.findChild<playback_controller*>();
            QSignalSpy started(controller, &playback_controller::playback_started);
            QSignalSpy opened(controller, &playback_controller::track_info_ready);
            QCOMPARE(text_of(window, "trackTitleLabel"), QString("809.tagged"));
            QTRY_COMPARE_WITH_TIMEOUT(text_of(window, "trackTitleLabel"), QString("Hyperballad"), 3000);
            QCOMPARE(text_of(window, "artistLabel"), QString("Björk"));
            QCOMPARE(text_of(window, "albumLabel"), QString("Post"));
            const QColor cover = cover_center(window);
            QVERIFY2(cover.green() > 100 && cover.red() < 30 && cover.blue() < 30, qPrintable(cover.name()));
            QVERIFY(window.findChild<lyrics_widget*>()->has_lyrics());
            QTest::qWait(100);
            // 只读取信息，不播放，进度保持不变。
            QVERIFY(started.isEmpty() && opened.isEmpty());
            QVERIFY(!controller->is_media_loaded());
            QCOMPARE(text_of(window, "timeLabel"), QString("0:03"));
            QCOMPARE(text_of(window, "durationLabel"), QString("0:12"));
            QCOMPARE(window.findChild<QSlider*>("progressSlider")->value(), 3000);
        }

        // 读取完成前播放别的歌曲，迟到的标签和封面不能显示出来。
        save(tagged);
        {
            playlist_window window;
            auto* controller = window.findChild<playback_controller*>();
            // 让读取结果先排入事件队列。
            QThread::msleep(100);
            QSignalSpy covers(controller, &playback_controller::cover_art_ready);
            QSignalSpy progress(controller, &playback_controller::progress_updated);
            emit window.findChild<music_library_view*>("musicLibraryView")->play_requested(plain);
            QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 3000);
            QCOMPARE(text_of(window, "trackTitleLabel"), QString("810.plain"));
            for (const auto& arguments : covers) QVERIFY(arguments.first().toByteArray().isEmpty());
        }

        // 没有标签时显示文件名和“未知歌手”；读取中退出也不能卡住或崩溃。
        save(plain);
        {
            playlist_window window;
            QTest::qWait(200);
            QCOMPARE(text_of(window, "trackTitleLabel"), QString("810.plain"));
            QCOMPARE(text_of(window, "artistLabel"), QString("未知歌手"));
        }
        for (int i = 0; i < 5; ++i) playlist_window window;
    }

    void playback_state_saved_while_playing()
    {
        const auto other = temp_.filePath("last-selection.wav");
        QVERIFY(QFile::copy(tone_, other));
        {
            playlist_window window;
            auto* manager = window.findChild<playlist_manager*>();
            QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, {tone_, other}));
            auto* list = window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0);
            for (int i = 0; i < 12; ++i)
                QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                                                  Q_ARG(playlist_row*, list->child(i % 2)), Q_ARG(int, 0)));
        }
        QCOMPARE(app_settings().value("playback/filePath").toString(), other);
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, {tone_}));
        auto* controller = window.findChild<playback_controller*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QSignalSpy progress(controller, &playback_controller::progress_updated);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                                          Q_ARG(playlist_row*, tree->topLevelItem(0)->child(0)), Q_ARG(int, 0)));
        app_settings saved;
        QTRY_COMPARE(saved.value("playback/filePath").toString(), tone_);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        QSignalSpy seek(controller, &playback_controller::seek_completed);
        controller->seek(5000);
        QTRY_VERIFY_WITH_TIMEOUT(!seek.isEmpty(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(saved.value("playback/positionMs").toLongLong() >= 4900, 1000);
        controller->stop();
    }

    void unknown_duration()
    {
        const QString file = temp_.filePath("unknown.mka");
        encode({"-i", tone_, "-c:a", "flac", "-live", "1", file});
        AVFormatContext* context = nullptr;
        QCOMPARE(avformat_open_input(&context, file.toUtf8().constData(), nullptr, nullptr), 0);
        QVERIFY(avformat_find_stream_info(context, nullptr) >= 0);
        QCOMPARE(context->duration, AV_NOPTS_VALUE);
        avformat_close_input(&context);

        playback_controller controller;
        QSignalSpy info(&controller, &playback_controller::track_info_ready);
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        controller.play_file(file);
        QTRY_COMPARE_WITH_TIMEOUT(info.count(), 1, 1000);
        QCOMPARE(info.first().first().toLongLong(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty() && progress.last().first().toLongLong() > 0, 1000);
        controller.stop();
    }

    void latest_seek()
    {
        playback_controller controller;
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QSignalSpy done(&controller, &playback_controller::seek_completed);
        QSignalSpy finished(&controller, &playback_controller::seek_finished);
        controller.play_file(tone_);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        controller.seek(1000);
        controller.seek(3000);
        controller.seek(6000);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 1500);
        QCOMPARE(done.count(), 1);
        QCOMPARE(done.last().first().toLongLong(), 6000);
        controller.seek(2000);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 1000);
        QCOMPARE(done.count(), 2);
        QCOMPARE(done.last().first().toLongLong(), 2000);

        // 放弃当前会话的排队跳转，下一首只应用它自己的起播位置。
        controller.seek(4000);
        controller.play_file(tone_, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 3, 1500);
        QCOMPARE(done.count(), 3);
        QCOMPARE(done.last().first().toLongLong(), 1000);
        controller.stop();
    }

    void paused_seek_data()
    {
        QTest::addColumn<int>("pause_ms");
        QTest::newRow("short") << 60;
        QTest::newRow("long") << 3500;
    }

    void paused_seek()
    {
        QFETCH(int, pause_ms);
        playback_controller controller;
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QSignalSpy done(&controller, &playback_controller::seek_finished);
        controller.play_file(tone_);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        controller.pause_resume();
        QTest::qWait(pause_ms);
        controller.seek(3000);
        QTRY_VERIFY_WITH_TIMEOUT(!done.isEmpty(), 1000);
        QTest::qWait(150);
        const qint64 paused_position = progress.last().first().toLongLong();
        QTest::qWait(200);
        QCOMPARE(progress.last().first().toLongLong(), paused_position);
        controller.pause_resume();
        QTRY_VERIFY_WITH_TIMEOUT(progress.last().first().toLongLong() > paused_position, 1000);
        controller.stop();
    }

    void background_progress()
    {
        playback_controller controller;
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        controller.set_background(true);
        controller.play_file(tone_);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty() && progress.last().first().toLongLong() >= 150, 1000);
        const auto start = progress.last().first().toLongLong();
        QTRY_VERIFY_WITH_TIMEOUT(progress.last().first().toLongLong() > start, 1000);
        QVERIFY(progress.last().first().toLongLong() - start >= 300);
        controller.set_background(false);
        progress.clear();
        QTRY_VERIFY_WITH_TIMEOUT(progress.size() >= 3, 1000);
        QVERIFY(progress.last().first().toLongLong() - progress.first().first().toLongLong() < 500);
        controller.stop();
    }

    void exit_while_decoding()
    {
        auto controller = std::make_unique<playback_controller>();
        QSignalSpy progress(controller.get(), &playback_controller::progress_updated);
        controller->play_file(tone_);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        // 让工作线程阻塞在下一包的同步交付上，再从 UI 线程销毁。
        QThread::msleep(50);
        controller.reset();
    }

    void rapid_switch()
    {
        playback_controller controller;
        for (int i = 0; i < 15; ++i)
        {
            controller.play_file(tone_, i % 2 == 0 ? 0 : 4000);
            QTest::qWait(5);
        }
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1500);
        for (int i = 0; i < 10; ++i)
        {
            controller.pause_resume();
            QTest::qWait(5);
            controller.pause_resume();
        }
        controller.stop();
    }

    void folder_cover_art()
    {
        QByteArray cover;
        const auto load_cover = [&cover](const QString& audio)
        {
            cover.clear();
            playback_controller controller;
            QSignalSpy covers(&controller, &playback_controller::cover_art_ready);
            QSignalSpy metadata(&controller, &playback_controller::lyrics_updated);
            controller.play_file(audio);
            QTRY_VERIFY_WITH_TIMEOUT(!metadata.isEmpty(), 3000);
            QTest::qWait(100);
            controller.stop();
            if (!covers.isEmpty()) cover = covers.last().first().toByteArray();
        };
        const auto read = [](const QString& path)
        {
            QFile file(path);
            return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray();
        };

        QDir dir(temp_.filePath("cover-album"));
        QVERIFY(dir.mkpath("."));
        const QString audio = dir.filePath("track.wav");
        QVERIFY(QFile::copy(tone_, audio));
        load_cover(audio);
        QVERIFY(cover.isEmpty());

        // 目录图片按 cover、folder、front、album 的顺序选用，文件名不区分大小写。
        QVERIFY(save_picture(dir.filePath("Folder.JPG"), Qt::blue));
        load_cover(audio);
        QCOMPARE(cover, read(dir.filePath("Folder.JPG")));
        QVERIFY(save_picture(dir.filePath("cover.png"), Qt::red));
        load_cover(audio);
        QCOMPARE(cover, read(dir.filePath("cover.png")));

        // 内嵌封面优先于目录图片。
        const QString picture = temp_.filePath("embedded-cover.jpg");
        QVERIFY(save_picture(picture, Qt::green));
        const QString embedded = dir.filePath("embedded.mp3");
        encode({"-i", tone_, "-i", picture, "-t", "1", "-map", "0:a", "-map", "1:v", "-c:v", "copy", "-disposition:v", "attached_pic", embedded});
        load_cover(embedded);
        QCOMPARE(cover, read(picture));
    }

    void external_lyrics()
    {
        QStringList lines;
        const auto load_lyrics = [&lines](const QString& audio)
        {
            lines.clear();
            playback_controller controller;
            QSignalSpy lyrics(&controller, &playback_controller::lyrics_updated);
            controller.play_file(audio);
            QTRY_VERIFY_WITH_TIMEOUT(!lyrics.isEmpty(), 3000);
            controller.stop();
            for (const auto& line : lyrics.last().first().value<QList<LyricLine>>()) lines.append(QString("%1 %2").arg(line.timestamp_ms).arg(line.text));
        };
        const auto write = [](const QString& path, const QByteArray& bytes)
        {
            QFile file(path);
            QVERIFY(file.open(QFile::WriteOnly));
            file.write(bytes);
        };

        // 常见的 GBK 编码 .lrc，扩展名大写。
        const QString gbk_audio = temp_.filePath("ext-gbk.wav");
        QVERIFY(QFile::copy(tone_, gbk_audio));
        write(temp_.filePath("ext-gbk.LRC"), QByteArray("[00:01.00]\xB5\xDA\xD2\xBB\xBE\xE4\n[00:02.50]\xB5\xDA\xB6\xFE\xBE\xE4\n"));
        load_lyrics(gbk_audio);
        QCOMPARE(lines, QStringList({"1000 第一句", "2500 第二句"}));

        // 整个文件不是 UTF-8 时按 GBK 解码，单个繁体字或中英相连也不例外。
        write(temp_.filePath("ext-gbk.LRC"), QByteArray("[00:01.00]\xEF\x4C\n[00:02.50]Love\xEF\x4C\n"));
        load_lyrics(gbk_audio);
        QCOMPARE(lines, QStringList({"1000 風", "2500 Love風"}));

        // 带 BOM 的 UTF-8 .lrc 优先于内嵌歌词。
        const QString embedded = temp_.filePath("ext-embedded.flac");
        encode({"-i", tone_, "-t", "3", "-metadata", "lyrics=[00:00.50]内嵌歌词", embedded});
        load_lyrics(embedded);
        QCOMPARE(lines, QStringList({"500 内嵌歌词"}));
        write(temp_.filePath("ext-embedded.lrc"), QByteArray("\xEF\xBB\xBF[00:00.80]外置歌词\n"));
        load_lyrics(embedded);
        QCOMPARE(lines, QStringList({"800 外置歌词"}));

        // 外置文件没有带时间的歌词时，仍使用内嵌歌词。
        write(temp_.filePath("ext-embedded.lrc"), QByteArray("只有文字没有时间\n"));
        load_lyrics(embedded);
        QCOMPARE(lines, QStringList({"500 内嵌歌词"}));
    }

    void gbk_metadata()
    {
        // 老 MP3 常把 GBK 中文写进标为 ISO-8859-1 的 ID3 帧。
        const QString plain = temp_.filePath("gbk-plain.mp3");
        encode({"-i", tone_, "-t", "1", "-id3v2_version", "0", "-write_xing", "0", plain});
        const auto frame = [](const char* id, const QByteArray& text)
        {
            QByteArray body = QByteArray(1, '\0') + text;
            QByteArray result(id, 4);
            for (int shift = 24; shift >= 0; shift -= 8) result.append(static_cast<char>((body.size() >> shift) & 0xFF));
            return result + QByteArray(2, '\0') + body;
        };
        const auto check = [&](const QByteArray& title, const QByteArray& artist, const QByteArray& album, const QStringList& expected)
        {
            const QByteArray frames = frame("TIT2", title) + frame("TPE1", artist) + frame("TALB", album);
            QByteArray tag("ID3\x03\x00\x00", 6);
            for (int shift = 21; shift >= 0; shift -= 7) tag.append(static_cast<char>((frames.size() >> shift) & 0x7F));
            QFile source(plain);
            QVERIFY(source.open(QFile::ReadOnly));
            const QString tagged = temp_.filePath("gbk-tagged.mp3");
            QFile target(tagged);
            QVERIFY(target.open(QFile::WriteOnly));
            target.write(tag + frames + source.readAll());
            target.close();

            playback_controller controller;
            QSignalSpy metadata(&controller, &playback_controller::metadata_ready);
            controller.play_file(tagged);
            QTRY_VERIFY_WITH_TIMEOUT(!metadata.isEmpty(), 3000);
            const auto values = metadata.last().first().value<QMap<QString, QString>>();
            QCOMPARE(QStringList({values.value("title"), values.value("artist"), values.value("album")}), expected);
            controller.stop();
        };
        check("\xB2\xE2\xCA\xD4\xB1\xEA\xCC\xE2", "\xB2\xE2\xCA\xD4\xB8\xE8\xCA\xD6", "Caf\xE9", {"测试标题", "测试歌手", "Café"});
        if (QTest::currentTestFailed()) return;
        check("T\xD0\xF4", "\xD6\xDC\xBD\xDC\xC2\xD7Jay", "\xC4\xC7\xD0\xA9\xC4\xEA", {"T恤", "周杰伦Jay", "那些年"});
        if (QTest::currentTestFailed()) return;
        // 繁体字的第二字节可能小于 0x80。
        check("\x96\x7C\xEF\x4C\xC6\xC6", "\xEF\x4C\xC0\x5E\xC0\x6D\xB4\xB5", "\x96\x7C\xEF\x4C\xC6\xC6 (Live)", {"東風破", "風繼續吹", "東風破 (Live)"});
    }

    void latin_tags()
    {
        const QList<QStringList> names{{"Mötley Crüe", "Björk", "Sigur Rós"},
                                       {"Señorita", "Die Ärzte", "Blue Öyster Cult"},
                                       {"für Elise", "Édith Piaf", "Queensrÿche"},
                                       {"Ça va", "Él", "Été"},
                                       {"Ölüm", "Ólöf Arnalds", "étés"},
                                       {"Canção", "Größenwahn", "CORAÇÃO"},
                                       {"La journée créée", "Þórr", "Äänet"}};
        const auto check = [](const QString& path, const QStringList& expected)
        {
            playback_controller controller;
            QSignalSpy metadata(&controller, &playback_controller::metadata_ready);
            controller.play_file(path);
            QTRY_VERIFY_WITH_TIMEOUT(!metadata.isEmpty(), 3000);
            const auto values = metadata.last().first().value<QMap<QString, QString>>();
            controller.stop();
            QCOMPARE(QStringList({values.value("title"), values.value("artist"), values.value("album")}), expected);

            // 音乐库与播放页的结果必须一致。
            playlist_manager manager;
            manager.initialize_and_load();
            QVERIFY(manager.add_songs_to_library({path}));
            QTRY_VERIFY_WITH_TIMEOUT(manager.get_library_songs().last().song.duration_ms > 0, 3000);
            const Song song = manager.get_library_songs().last().song;
            QCOMPARE(song.file_path, path);
            QCOMPARE(QStringList({song.title, song.artist, song.album}), expected);
        };
        // ID3v1 没有编码标记，FFmpeg 原样返回字节，西文和 GBK 中文都要能识别。
        const auto id3v1 = [this](const QString& name, const QByteArrayList& tags)
        {
            const QString path = temp_.filePath(name);
            encode({"-i", tone_, "-t", "0.3", "-id3v2_version", "0", "-write_xing", "0", path});
            QByteArray trailer("TAG");
            for (const auto& tag : tags) trailer.append(tag.leftJustified(30, '\0'));
            QFile file(path);
            if (file.open(QFile::Append)) file.write(trailer.leftJustified(128, '\0'));
            return path;
        };
        check(id3v1("latin-v1.mp3", {"F\xFCr Elise", "Bj\xF6rk", "Sigur R\xF3s"}), {"Für Elise", "Björk", "Sigur Rós"});
        if (QTest::currentTestFailed()) return;
        check(id3v1("gbk-v1.mp3", {"\xB2\xE2\xCA\xD4 Live", "\xB2\xE2\xCA\xD4\xB8\xE8\xCA\xD6", "Best"}), {"测试 Live", "测试歌手", "Best"});
        if (QTest::currentTestFailed()) return;
        check(id3v1("gbk-v1-traditional.mp3", {"\x96\x7C\xEF\x4C\xC6\xC6", "\xEF\x4C\xC0\x5E\xC0\x6D\xB4\xB5", "Best"}), {"東風破", "風繼續吹", "Best"});
        if (QTest::currentTestFailed()) return;

        const auto tagged = [this](const QString& name, const QStringList& tags)
        {
            const QString path = temp_.filePath(name);
            encode({"-i", tone_, "-t", "0.3", "-metadata", "title=" + tags[0], "-metadata", "artist=" + tags[1], "-metadata", "album=" + tags[2], path});
            return path;
        };
        for (int i = 0; i < names.size(); ++i)
        {
            check(tagged(QString("latin-%1.mp3").arg(i), names[i]), names[i]);
            if (QTest::currentTestFailed()) return;
        }
        // 这些容器的标签规范为 UTF-8，高位字符成对出现也不能还原成 GBK。
        for (const QString& extension : {QString("flac"), QString("ogg"), QString("m4a")})
        {
            const QStringList tags{"La journée créée", "Þórr", "Björk"};
            check(tagged("latin-pairs." + extension, tags), tags);
            if (QTest::currentTestFailed()) return;
        }
    }

    // 旧版本把部分单字歌手存成了空白，升级后重新扫描一次。
    void blank_tags_rescanned()
    {
        const QString path = temp_.filePath("blank-artist.mp3");
        encode({"-i", tone_, "-t", "0.3", "-metadata", "title=Song", "-metadata", "artist=岚", "-metadata", "album=Album", path});
        const auto artist = [](playlist_manager& manager) { return manager.get_library_songs().value(0).song.artist; };
        {
            playlist_manager manager;
            manager.initialize_and_load();
            QVERIFY(manager.add_songs_to_library({path}));
            QTRY_COMPARE_WITH_TIMEOUT(artist(manager), QString("岚"), 3000);
            QSqlQuery query;
            QVERIFY(query.exec("UPDATE Songs SET artist = ''"));
            QVERIFY(query.exec("PRAGMA user_version = 1"));
        }
        playlist_manager manager;
        manager.initialize_and_load();
        QTRY_COMPARE_WITH_TIMEOUT(artist(manager), QString("岚"), 3000);
    }

    void legacy_tags_rescanned()
    {
        const auto tagged = [this](const QString& name, const QString& artist)
        {
            const QString path = temp_.filePath(name);
            encode({"-i", tone_, "-t", "0.3", "-metadata", "title=Song", "-metadata", "artist=" + artist, "-metadata", "album=Album", path});
            return path;
        };
        const QString affected = tagged("legacy-affected.mp3", "Björk");
        const QString ascii = tagged("legacy-ascii.mp3", "ABBA");
        const QString offline = tagged("legacy-offline.mp3", "Björk");
        const QString marker = tagged("legacy-marker.mp3", "ABBA");
        const auto song_of = [](playlist_manager& manager, const QString& path)
        {
            for (const auto& entry : manager.get_library_songs())
            {
                if (entry.song.file_path == path) return entry.song;
            }
            return Song{};
        };
        const auto run = [](const QString& sql)
        {
            QSqlQuery query;
            QVERIFY2(query.exec(sql), qPrintable(sql));
        };
        qint64 playlist_id = -1;
        {
            playlist_manager manager;
            manager.initialize_and_load();
            playlist_id = manager.get_all_playlists().first().id;
            QVERIFY(manager.add_songs_to_playlist(playlist_id, {affected, ascii, offline}));
            QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 3000);
            // 还原成旧版本留下的数据库；ascii 的歌手与文件不同，被重扫就会变。
            run("UPDATE Songs SET artist = 'Bj鰎k', duration_ms = 4321, play_count = 7");
            run("UPDATE Songs SET artist = 'Kept' WHERE file_name = 'legacy-ascii.mp3'");
            run("PRAGMA user_version = 0");
            run("CREATE TRIGGER reject_title BEFORE UPDATE OF title ON Songs BEGIN SELECT RAISE(ABORT, 'injected upgrade failure'); END");
        }
        QVERIFY(QFile::rename(offline, offline + ".away"));
        {
            // 升级失败不影响使用，下次启动重试。
            playlist_manager manager;
            manager.initialize_and_load();
            QCOMPARE(manager.get_playlist_by_id(playlist_id).songs.size(), 3);
            QCOMPARE(song_of(manager, affected).title, QString("Song"));
            run("DROP TRIGGER reject_title");
        }
        {
            playlist_manager manager;
            manager.initialize_and_load();
            QTRY_COMPARE_WITH_TIMEOUT(song_of(manager, affected).artist, QString("Björk"), 3000);
            QCOMPARE(song_of(manager, affected).title, QString("Song"));
            QCOMPARE(song_of(manager, ascii).artist, QString("Kept"));
            QCOMPARE(song_of(manager, offline).artist, QString("Bj鰎k"));
            QCOMPARE(song_of(manager, offline).album, QString("Album"));
            QCOMPARE(manager.get_playlist_by_id(playlist_id).songs.size(), 3);
            for (const auto& entry : manager.get_library_songs()) QCOMPARE(entry.song.duration_ms, qint64{4321});
            QSqlQuery counts("SELECT COUNT(*) FROM Songs WHERE play_count = 7");
            QVERIFY(counts.next());
            QCOMPARE(counts.value(0).toInt(), 3);
        }
        QVERIFY(QFile::rename(offline + ".away", offline));
        {
            // 文件恢复后补上重扫。
            playlist_manager manager;
            manager.initialize_and_load();
            QTRY_COMPARE_WITH_TIMEOUT(song_of(manager, offline).artist, QString("Björk"), 3000);
            run("UPDATE Songs SET artist = '保留' WHERE file_name = 'legacy-affected.mp3'");
        }
        // 升级只做一次：扫描按入队顺序进行，marker 完成时不应再有别的歌曲被重扫。
        playlist_manager manager;
        manager.initialize_and_load();
        QVERIFY(manager.add_songs_to_library({marker}));
        QTRY_COMPARE_WITH_TIMEOUT(song_of(manager, marker).artist, QString("ABBA"), 3000);
        QCOMPARE(song_of(manager, affected).artist, QString("保留"));
    }

    void uppercase_tag_labels()
    {
        const QString path = temp_.filePath("uppercase.flac");
        encode({"-i", tone_, "-metadata", "TITLE=Hyperballad", "-metadata", "ARTIST=Björk", "-metadata", "ALBUM=Post",
                "-metadata", "LYRICS=[00:00.50]内嵌歌词", path});
        playlist_window window;
        auto* controller = window.findChild<playback_controller*>();
        QSignalSpy lyrics(controller, &playback_controller::lyrics_updated);
        controller->play_file(path);
        QTRY_COMPARE_WITH_TIMEOUT(window.findChild<QLabel*>("artistLabel")->text(), QString("Björk"), 2000);
        QCOMPARE(window.findChild<QLabel*>("trackTitleLabel")->text(), QString("Hyperballad"));
        QCOMPARE(window.findChild<QLabel*>("albumLabel")->text(), QString("Post"));
        QTRY_VERIFY_WITH_TIMEOUT(!lyrics.isEmpty(), 1000);
        const auto lines = lyrics.last().first().value<QList<LyricLine>>();
        QCOMPARE(lines.size(), 1);
        QCOMPARE(lines.first().text, QString("内嵌歌词"));
        controller->stop();
    }

    void formats()
    {
        for (const QString& extension : {QString("wav"), QString("flac"), QString("mp3"), QString("aac")})
        {
            const QString file = temp_.filePath("short." + extension);
            encode({"-i", tone_, "-t", "0.3", file});
            playback_controller controller;
            QSignalSpy finished(&controller, &playback_controller::playback_finished);
            QSignalSpy errors(&controller, &playback_controller::playback_error);
            controller.play_file(file);
            QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 1500);
            QCOMPARE(errors.count(), 0);
            controller.stop();
        }

        decode_result first, replay, tail;
        decode_all(tone_, first);
        decode_all(tone_, replay);
        decode_all(tone_, tail, 9000, 0.5);
        for (const auto* result : {&first, &replay, &tail})
        {
            QCOMPARE(result->errors, QStringList());
            QCOMPARE(result->finished, 1);
            QCOMPARE(result->duration_ms, 12000);
            QCOMPARE(result->format.sample_rate, 48000);
            QCOMPARE(result->format.channels, 1);
        }
        QCOMPARE(first.samples.size(), size_t{12 * 48000});
        QVERIFY(first.samples == replay.samples);
        QCOMPARE(tail.samples.size(), size_t{3 * 48000});
        QVERIFY(std::equal(tail.samples.cbegin(), tail.samples.cend(), first.samples.cbegin() + 9 * 48000));
    }

    void mid_stream_format_change_data()
    {
        QTest::addColumn<QStringList>("first");
        QTest::addColumn<QStringList>("second");
        const QStringList stereo{"-ac", "2"};
        const QStringList mono{"-ac", "1"};
        const QStringList low_rate{"-ac", "1", "-ar", "22050"};
        QTest::newRow("stereo_to_mono") << stereo << mono;
        QTest::newRow("mono_to_stereo") << mono << stereo;
        QTest::newRow("rate_down") << mono << low_rate;
        QTest::newRow("rate_up") << low_rate << mono;
        QTest::newRow("rate_and_channels") << stereo << low_rate;
    }

    void mid_stream_format_change()
    {
        QFETCH(QStringList, first);
        QFETCH(QStringList, second);
        const QString file = temp_.filePath("joined.mp3");
        encode_joined_mp3(file, first, second);
        decode_result result;
        decode_all(file, result);
        QCOMPARE(result.errors, QStringList());
        QCOMPARE(result.finished, 1);
        QVERIFY2(std::abs(result.seconds() - 4.0) < 0.2, qPrintable(QString::number(result.seconds())));
        const double before = result.frequency(0.5, 1.5);
        const double after = result.frequency(2.5, 3.5);
        QVERIFY2(std::abs(before - 440) < 5, qPrintable(QString::number(before)));
        QVERIFY2(std::abs(after - 880) < 5, qPrintable(QString::number(after)));
    }

    void seek_across_format_change()
    {
        const QString raw = temp_.filePath("joined-seek.mp3");
        encode_joined_mp3(raw, {"-ac", "2"}, {"-ac", "1", "-ar", "22050"});
        // Matroska 保存准确的时间戳，跳转位置才有可比的基准。
        const QString file = temp_.filePath("joined-seek.mkv");
        encode({"-i", raw, "-c", "copy", file});
        // 参数变化前跳回开头的结果作为基准；从后一段跳回须逐采样一致，不能带出跳转前的残留。
        decode_result whole;
        decode_all(file, whole, 0, 1.0);
        QCOMPARE(whole.errors, QStringList());
        decode_result restarted;
        decode_all(file, restarted, 0, 3.0);
        QCOMPARE(restarted.errors, QStringList());
        QCOMPARE(restarted.samples.size(), whole.samples.size());
        QVERIFY(restarted.samples == whole.samples);

        // 跳进采样率不同的后一段，剩余时长须对应目标位置。
        decode_result later;
        decode_all(file, later, 3000, 0.5);
        QCOMPARE(later.errors, QStringList());
        QVERIFY2(std::abs(later.seconds() - (whole.seconds() - 3.0)) < 0.005,
                 qPrintable(QString("%1 %2").arg(later.seconds()).arg(whole.seconds())));
        decode_result repeated;
        decode_all(file, repeated, 3000, 3.5);
        QCOMPARE(repeated.errors, QStringList());
        QCOMPARE(repeated.samples.size(), later.samples.size());
        QVERIFY(repeated.samples == later.samples);
        const double pitch = later.frequency(0.1, 0.9);
        QVERIFY2(std::abs(pitch - 880) < 5, qPrintable(QString::number(pitch)));
    }

    void damaged_flac_frame()
    {
        const QString file = temp_.filePath("damaged.flac");
        encode({"-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=5", file});
        QFile flac(file);
        QVERIFY(flac.open(QFile::ReadWrite));
        // 破坏中间一帧的帧头，它会并入前一帧的数据包，错误在取帧而不是送包时出现。
        const qsizetype header = flac.readAll().indexOf(QByteArray("\xFF\xF8", 2), flac.size() / 2);
        QVERIFY(header > 0);
        QVERIFY(flac.seek(header));
        QCOMPARE(flac.write(QByteArray(64, '\x55')), qint64{64});
        flac.close();
        decode_result result;
        decode_all(file, result);
        QCOMPARE(result.errors, QStringList());
        QCOMPARE(result.finished, 1);
        QVERIFY2(result.seconds() > 4.7 && result.seconds() < 5.1, qPrintable(QString::number(result.seconds())));
    }

    void undecodable_audio_reports_error()
    {
        const QString file = temp_.filePath("undecodable.flac");
        encode({"-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=5", file});
        QFile flac(file);
        QVERIFY(flac.open(QFile::ReadWrite));
        QByteArray data = flac.readAll();
        // 保留各帧的帧头，只破坏帧内容，使文件能打开但没有一帧能解码。
        const QByteArray sync("\xFF\xF8", 2);
        int frames = 0;
        for (qsizetype at = data.indexOf(sync); at >= 0; at = data.indexOf(sync, at + 2))
        {
            const qsizetype next = data.indexOf(sync, at + 2);
            const qsizetype end = next < 0 ? data.size() : next;
            for (qsizetype i = at + 16; i < end; ++i) data[i] = '\x55';
            ++frames;
        }
        QVERIFY(frames > 10);
        QVERIFY(flac.seek(0));
        QCOMPARE(flac.write(data), data.size());
        flac.close();

        playback_controller controller;
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        controller.play_file(file);
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 3000);
        QTest::qWait(150);
        QCOMPARE(errors.count(), 1);
        QCOMPARE(finished.count(), 0);
        QVERIFY(!controller.is_media_loaded());
    }

    void long_frames()
    {
        // TTA 每帧约 1.04 秒。
        const QString file = temp_.filePath("long-frames.tta");
        encode({"-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=60", file});
        decode_result whole;
        decode_all(file, whole);
        QCOMPARE(whole.errors, QStringList());
        QCOMPARE(whole.samples.size(), size_t{60 * 44100});

        decode_result later;
        decode_all(file, later, 30500, 5.0);
        QCOMPARE(later.errors, QStringList());
        QVERIFY2(std::abs(later.seconds() - 29.5) < 0.005, qPrintable(QString::number(later.seconds())));
        const std::vector<qint16> expected(whole.samples.end() - static_cast<std::ptrdiff_t>(later.samples.size()), whole.samples.end());
        QVERIFY(later.samples == expected);
    }

    void low_sample_rate_playback()
    {
        // 设备缓冲按采样率换算，停止时不能让界面等待过长的缓冲播完。
        for (const int rate : {8000, 2000})
        {
            const QString file = temp_.filePath(QString("rate-%1.wav").arg(rate));
            encode({"-f", "lavfi", "-i", QString("sine=frequency=440:sample_rate=%1:duration=5").arg(rate), "-ar", QString::number(rate), file});
            decode_result result;
            decode_all(file, result);
            QCOMPARE(result.errors, QStringList());
            QVERIFY2(std::abs(result.seconds() - 5.0) < 0.05, qPrintable(QString::number(result.seconds())));
            const double pitch = result.frequency(1.0, 4.0);
            QVERIFY2(std::abs(pitch - 440) < 5, qPrintable(QString::number(pitch)));

            playback_controller controller;
            QSignalSpy errors(&controller, &playback_controller::playback_error);
            QSignalSpy progress(&controller, &playback_controller::progress_updated);
            controller.play_file(file);
            QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty() && progress.last().first().toLongLong() > 300, 3000);
            QCOMPARE(errors.count(), 0);
            QElapsedTimer timer;
            timer.start();
            controller.stop();
            QVERIFY2(timer.elapsed() < 250, qPrintable(QString("%1 Hz 停止用时 %2 ms").arg(rate).arg(timer.elapsed())));
        }

        // 只有几赫兹的采样率不可能是声音，应报错而不是长时间占用设备。
        QFile wav(temp_.filePath("rate-8000.wav"));
        QVERIFY(wav.open(QFile::ReadWrite));
        QVERIFY(wav.seek(24));
        QCOMPARE(wav.write(QByteArray("\x07\0\0\0", 4)), qint64{4});
        wav.close();
        playback_controller controller;
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        controller.play_file(wav.fileName());
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 3000);
        QVERIFY(!controller.is_media_loaded());
    }

    void channel_counts()
    {
        for (int channels = 1; channels <= 8; ++channels)
        {
            const QString file = temp_.filePath(QString("channels-%1.wav").arg(channels));
            QString pan = QString("pan=%1c").arg(channels);
            for (int i = 0; i < channels; ++i) pan += QString("|c%1=c0").arg(i);
            encode({"-i", tone_, "-t", "0.5", "-af", pan, file});
            decode_result result;
            decode_all(file, result);
            QCOMPARE(result.errors, QStringList());
            // SDL 不支持 3、5 声道，下混为立体声；其余保持原样。
            QCOMPARE(result.format.channels, channels == 3 || channels == 5 ? 2 : channels);
            QVERIFY2(std::abs(result.seconds() - 0.5) < 0.01, qPrintable(QString::number(result.seconds())));
            const double pitch = result.frequency(0.1, 0.4);
            QVERIFY2(std::abs(pitch - 440) < 10, qPrintable(QString::number(pitch)));

            if (channels != 3 && channels != 5) continue;
            playback_controller controller;
            QSignalSpy finished(&controller, &playback_controller::playback_finished);
            QSignalSpy errors(&controller, &playback_controller::playback_error);
            controller.play_file(file);
            QTRY_VERIFY_WITH_TIMEOUT(finished.count() + errors.count() > 0, 3000);
            QVERIFY2(errors.isEmpty(), qPrintable(QString("%1 声道").arg(channels)));
        }
    }

    void read_error_after_buffered_audio()
    {
        const QString file = temp_.filePath("broken.wv");
        encode_broken_file(file, 2);
        playback_controller controller;
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        controller.play_file(file);
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 5000);
        QCOMPARE(errors.first().first().toString(), QString("读取音频数据失败"));
        // 出错前的 2 秒都已解码，应先播完。
        QVERIFY(!progress.isEmpty());
        QVERIFY2(progress.last().first().toLongLong() > 1700, qPrintable(progress.last().first().toString()));
        QVERIFY(!controller.is_media_loaded());
        QTest::qWait(200);
        QCOMPARE(errors.count(), 1);
        QCOMPARE(finished.count(), 0);

        // 切歌后不得带上上一首待报的错误。
        progress.clear();
        controller.play_file(file);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        QTest::qWait(200);
        controller.play_file(tone_, 11500);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 3000);
        QCOMPARE(errors.count(), 1);
    }

    void read_error_while_paused()
    {
        const QString file = temp_.filePath("broken-paused.wv");
        encode_broken_file(file, 1);
        playback_controller controller;
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        controller.play_file(file);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        controller.pause_resume();
        QTest::qWait(500);
        QCOMPARE(errors.count(), 0);
        QVERIFY(controller.is_media_loaded());
        controller.pause_resume();
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 5000);
        QVERIFY2(progress.last().first().toLongLong() > 700, qPrintable(progress.last().first().toString()));

        // 界面忙时声音已播完，随后才处理暂停：等用户恢复或跳转时再报告。
        for (const bool resume : {true, false})
        {
            errors.clear();
            progress.clear();
            controller.play_file(file);
            QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
            QTest::qWait(200);
            QThread::msleep(1500);
            controller.pause_resume();
            QTest::qWait(200);
            QCOMPARE(errors.count(), 0);
            if (resume) controller.pause_resume();
            else controller.seek(500);
            QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 1000);
            QVERIFY(!controller.is_media_loaded());
        }
        QCOMPARE(finished.count(), 0);
    }

    void read_error_cleared_by_seek()
    {
        // 破坏后半部分的一个 WavPack 块头，读到该处时出错；写回原内容后可以继续读取。
        const QString path = temp_.filePath("broken-seek.wv");
        encode({"-f", "lavfi", "-i", "anoisesrc=sample_rate=44100:duration=3", path});
        QFile file(path);
        QVERIFY(file.open(QFile::ReadWrite));
        const qsizetype header = file.readAll().lastIndexOf("wvpk");
        QVERIFY(header > 0);
        const auto write_header = [&](const char* text) { return file.seek(header) && file.write(text, 4) == 4 && file.flush(); };
        QVERIFY(write_header("xxxx"));

        playback_controller controller;
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QSignalSpy sought(&controller, &playback_controller::seek_finished);
        controller.play_file(path);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        controller.pause_resume();
        QTest::qWait(300);
        QCOMPARE(errors.count(), 0);

        QVERIFY(write_header("wvpk"));
        controller.seek(500);
        QTRY_COMPARE_WITH_TIMEOUT(sought.count(), 1, 1000);
        QCOMPARE(sought.first().first().toBool(), true);
        controller.pause_resume();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QVERIFY2(progress.last().first().toLongLong() > 2700, qPrintable(progress.last().first().toString()));
        QCOMPARE(errors.count(), 0);

        // 仍然无法读取时，跳转后播完重新解码的部分再报告。
        QVERIFY(write_header("xxxx"));
        progress.clear();
        controller.play_file(path);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        controller.seek(1000);
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 4000);
        QVERIFY2(progress.last().first().toLongLong() > 1700, qPrintable(progress.last().first().toString()));
        QCOMPARE(finished.count(), 1);
    }

    void huge_duration_progress_range()
    {
        // 损坏的 Xing 帧数使时长约为 26 亿毫秒，超出进度条的 int 范围。
        const QString file = temp_.filePath("huge-duration.mp3");
        encode({"-i", tone_, "-t", "1", file});
        QFile mp3(file);
        QVERIFY(mp3.open(QFile::ReadWrite));
        const QByteArray data = mp3.readAll();
        const qsizetype header = qMax(data.indexOf("Xing"), data.indexOf("Info"));
        QVERIFY(header > 0);
        QVERIFY(mp3.seek(header + 8));
        QCOMPARE(mp3.write(QByteArray("\x06\xff\xff\xff", 4)), qint64{4});
        mp3.close();

        playback_controller controller;
        player_window window(&controller, nullptr);
        QSignalSpy info(&controller, &playback_controller::track_info_ready);
        controller.play_file(file);
        QTRY_COMPARE_WITH_TIMEOUT(info.count(), 1, 1000);
        QVERIFY(info.first().first().toLongLong() > std::numeric_limits<int>::max());
        QCOMPARE(window.findChild<QSlider*>("progressSlider")->maximum(), std::numeric_limits<int>::max());
        controller.stop();
    }

    void flac_frame_with_absurd_rate()
    {
        const QString file = temp_.filePath("absurd-rate.flac");
        encode({"-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=3", file});
        QFile flac(file);
        QVERIFY(flac.open(QFile::ReadWrite));
        QByteArray data = flac.readAll();
        const auto crc = [](const QByteArray& bytes, int width, int polynomial)
        {
            int value = 0;
            for (const char byte : bytes)
            {
                value ^= static_cast<uchar>(byte) << (width - 8);
                for (int bit = 0; bit < 8; ++bit) value = ((value << 1) ^ ((value >> (width - 1)) != 0 ? polynomial : 0)) & ((1 << width) - 1);
            }
            return value;
        };
        // 按帧头校验找出各帧的位置和帧头长度。
        QList<QPair<qsizetype, qsizetype>> frames;
        for (qsizetype at = data.indexOf("\xFF\xF8"); at >= 0; at = data.indexOf("\xFF\xF8", at + 1))
        {
            for (qsizetype length = 5; length < 16; ++length)
            {
                if (crc(data.mid(at, length), 8, 0x07) != static_cast<uchar>(data.at(at + length))) continue;
                frames.append({at, length});
                break;
            }
        }
        QVERIFY(frames.size() > 10);
        // 第 6 帧的采样率改为 10 Hz，并修正两处校验。
        const auto [begin, length] = frames[5];
        const qsizetype end = frames[6].first;
        QByteArray frame = data.mid(begin, length);
        frame[2] = static_cast<char>((frame[2] & 0xF0) | 13);
        frame.append(QByteArray("\0\x0A", 2));
        frame.append(static_cast<char>(crc(frame, 8, 0x07)));
        frame.append(data.mid(begin + length + 1, end - begin - length - 3));
        const int checksum = crc(frame, 16, 0x8005);
        frame.append(static_cast<char>(checksum >> 8)).append(static_cast<char>(checksum));
        data.replace(begin, end - begin, frame);
        QVERIFY(flac.seek(0));
        QCOMPARE(flac.write(data), data.size());
        flac.close();

        decode_result result;
        decode_all(file, result);
        QCOMPARE(result.errors, QStringList());
        QCOMPARE(result.finished, 1);
        // 只少了异常的一帧。
        QVERIFY2(result.seconds() > 2.8 && result.seconds() < 3.0, qPrintable(QString::number(result.seconds())));
    }

    void mid_stream_large_rate_change()
    {
        const QStringList low{"-ac", "1", "-ar", "8000"};
        const QStringList high{"-ac", "1", "-ar", "48000"};
        for (const auto& [first, second] : {std::pair{low, high}, std::pair{high, low}})
        {
            const QString file = temp_.filePath("joined-rates.mp3");
            encode_joined_mp3(file, first, second);
            decode_result result;
            decode_all(file, result);
            QCOMPARE(result.errors, QStringList());
            // 8 kHz 的 MP3 编码延迟约 0.2 秒。
            QVERIFY2(result.seconds() > 3.9 && result.seconds() < 4.3, qPrintable(QString::number(result.seconds())));
            const double before = result.frequency(0.5, 1.5);
            const double after = result.frequency(2.6, 3.6);
            QVERIFY2(std::abs(before - 440) < 5, qPrintable(QString::number(before)));
            QVERIFY2(std::abs(after - 880) < 5, qPrintable(QString::number(after)));
        }
    }

    void mp4_timestamp_overflow()
    {
        // 时间基改为 1 秒，后续分片的起始时间接近 64 位上限。
        const QString file = temp_.filePath("huge-pts.mp4");
        encode({"-i", tone_, "-t", "2", "-c:a", "aac", "-movflags", "frag_keyframe+empty_moov+default_base_moof", "-frag_duration", "300000", file});
        QFile mp4(file);
        QVERIFY(mp4.open(QFile::ReadWrite));
        QByteArray data = mp4.readAll();
        const qsizetype mdhd = data.indexOf("mdhd");
        QVERIFY(mdhd > 0);
        data.replace(mdhd + 16, 4, QByteArray("\0\0\0\x01", 4));
        int fragments = 0;
        for (qsizetype at = data.indexOf("tfdt"); at >= 0; at = data.indexOf("tfdt", at + 1))
        {
            if (++fragments == 1) continue;
            data.replace(at + 8, 8, QByteArray("\x40\0\0\0\0\0", 6) + static_cast<char>(fragments * 8) + '\0');
        }
        QVERIFY(fragments > 2);
        QVERIFY(mp4.seek(0));
        QCOMPARE(mp4.write(data), data.size());
        mp4.close();

        std::atomic<bool> done{false};
        qint64 duration = -1;
        QList<qint64> times;
        audio_decoder decoder;
        connect(&decoder, &audio_decoder::duration_ready, &decoder, [&](qint64, qint64 duration_ms, const pcm_format&)
        {
            duration = duration_ms;
            decoder.resume_decoding();
        }, Qt::DirectConnection);
        connect(&decoder, &audio_decoder::packet_ready, &decoder, [&](qint64, const std::shared_ptr<audio_packet>& packet)
        {
            if (packet == nullptr) done = true;
            else times.append(packet->ms);
        }, Qt::DirectConnection);
        decoder.start_decoding(1, file);
        QTRY_VERIFY_WITH_TIMEOUT(done.load(), 5000);
        decoder.shutdown();
        // 无法换算的时长按未知处理，无法换算的时间戳接着前一帧计时。
        QCOMPARE(duration, qint64{0});
        QVERIFY(times.size() > 20);
        QVERIFY(std::is_sorted(times.cbegin(), times.cend()));
    }

    void missing_file_notice()
    {
        playback_controller controller;
        const QString missing = temp_.filePath("missing-notice.wav");
        QSignalSpy started(&controller, &playback_controller::playback_started);
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        QSignalSpy unavailable(&controller, &playback_controller::file_unavailable);
        controller.play_file(missing);
        QCOMPARE(unavailable.count(), 1);
        QCOMPARE(unavailable.first().first().toString(), missing);
        QCOMPARE(errors.count(), 0);
        QCOMPARE(started.count(), 0);
        QVERIFY(!controller.is_media_loaded());
    }

    void decoder_open_failure_log()
    {
        // 没有音频流的文件以前只提示“无法打开音频文件”，日志里看不出失败在哪一步。
        const QString image = temp_.filePath("no-audio.jpg");
        QVERIFY(save_picture(image, Qt::red));
        std::ostringstream output;
        auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(output);
        auto& sinks = spdlog::default_logger()->sinks();
        sinks.push_back(sink);
        DEFER(sinks.pop_back());
        {
            playback_controller controller;
            QSignalSpy errors(&controller, &playback_controller::playback_error);
            controller.play_file(image);
            QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty(), 3000);
        }
        const QString text = QString::fromStdString(output.str());
        QVERIFY2(text.contains("打开音频失败 session 1 file " + image + " step av_find_best_stream"), qPrintable(text));
        QVERIFY2(text.contains("解码器错误 session 1 error"), qPrintable(text));
    }

    void playback_underrun_log()
    {
        // 播放中缓冲区被取空会造成卡顿，以前日志里没有任何痕迹。
        std::ostringstream output;
        auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(output);
        auto& sinks = spdlog::default_logger()->sinks();
        sinks.push_back(sink);
        DEFER(sinks.pop_back());
        audio_player player;
        const pcm_format format{44100, 1};
        player.start_playback(1, format);
        // 起播时队列本来就是空的，不算欠载。
        QTest::qWait(300);
        QVERIFY2(!QString::fromStdString(output.str()).contains("播放缓冲欠载"), output.str().c_str());
        const auto underruns = [&] { return QString::fromStdString(output.str()).count("播放缓冲欠载 session 1 count "); };
        for (int count = 1; count <= 2; ++count)
        {
            auto packet = std::make_shared<audio_packet>();
            packet->ms = (count - 1) * 200;
            packet->data.resize(44100 * 2 / 5);
            player.enqueue_packet(1, packet);
            QTRY_COMPARE_WITH_TIMEOUT(underruns(), count, 3000);
            QTest::qWait(150);
            QCOMPARE(underruns(), count);
            const auto expected = QString("播放缓冲欠载 session 1 count %1 position_ms").arg(count);
            QVERIFY2(QString::fromStdString(output.str()).contains(expected), output.str().c_str());
        }
        player.stop_playback();
    }

    void playback_events_log()
    {
        std::ostringstream output;
        auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(output);
        auto& sinks = spdlog::default_logger()->sinks();
        sinks.push_back(sink);
        spdlog::set_level(spdlog::level::info);
        DEFER(sinks.pop_back(); spdlog::set_level(spdlog::level::warn));
        const QString short_tone = temp_.filePath("short-tone.wav");
        encode({"-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=0.5", short_tone});
        {
            playback_controller controller;
            QSignalSpy finished(&controller, &playback_controller::playback_finished);
            controller.play_file(short_tone);
            QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty(), 3000);
        }
        const QRegularExpression completed("播放完成 session 1 position_ms \\d+ duration_ms 500");
        QVERIFY2(QString::fromStdString(output.str()).contains(completed), output.str().c_str());

        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        manager->add_songs_to_playlist(id, {tone_, short_tone});
        auto* list = window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::ListLoop)));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, list->child(0)), Q_ARG(int, 0)));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_previous_requested"));
        QVERIFY(QMetaObject::invokeMethod(&window, "handle_playback_finished"));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
        const QString text = QString::fromStdString(output.str());
        QVERIFY2(text.contains("播放模式 mode 列表循环"), qPrintable(text));
        QVERIFY2(text.contains("请求下一首 mode 列表循环"), qPrintable(text));
        QVERIFY2(text.contains("请求上一首 mode 列表循环"), qPrintable(text));
        QVERIFY2(text.contains("自然播完 mode 列表循环"), qPrintable(text));
    }

    void log_forwarding()
    {
        const auto previous = spdlog::default_logger();
        const QString path = temp_.filePath("forward.log");
        init_log(path);
        qWarning("转发测试警告");
        av_log(nullptr, AV_LOG_ERROR, "转发测试错误\n");
        av_log(nullptr, AV_LOG_INFO, "不应转发的信息\n");
        qInstallMessageHandler(nullptr);
        av_log_set_callback(av_log_default_callback);
        spdlog::set_default_logger(previous);
        spdlog::set_level(spdlog::level::warn);

        QFile file(path);
        QVERIFY(file.open(QFile::ReadOnly));
        const QString text = QString::fromUtf8(file.readAll());
        QVERIFY2(text.contains("qt 转发测试警告"), qPrintable(text));
        QVERIFY2(text.contains("ffmpeg 转发测试错误"), qPrintable(text));
        QVERIFY2(!text.contains("不应转发的信息"), qPrintable(text));
    }

    void log_file_unwritable()
    {
        const auto previous = spdlog::default_logger();
        const auto restore = [&]
        {
            qInstallMessageHandler(nullptr);
            av_log_set_callback(av_log_default_callback);
            spdlog::set_default_logger(previous);
            spdlog::set_level(spdlog::level::warn);
        };
        DEFER(restore());
        // 父目录是普通文件，日志文件无法创建。
        init_log(tone_ + "/MusicPlayer.log");
        QCOMPARE(spdlog::default_logger()->sinks().size(), size_t{1});
        LOG_WARN("只写控制台");
    }

    void invalid_files()
    {
        const QString corrupt = temp_.filePath("corrupt.mp3");
        QFile file(corrupt);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("invalid audio");
        file.close();
        playback_controller controller;
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        controller.play_file(corrupt);
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 1000);
        QCOMPARE(errors.first().first().toString(), QString("无法打开音频文件"));
        QVERIFY(!controller.is_media_loaded());
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        controller.play_file(tone_);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        controller.stop();
    }

    void startup_seek()
    {
        playback_controller controller;
        QSignalSpy done(&controller, &playback_controller::seek_completed);
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        controller.play_file(tone_, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 1000);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty() && progress.last().first().toLongLong() >= 3000, 1000);
        controller.seek(12000);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 1000);
        QTest::qWait(150);
        QCOMPARE(finished.count(), 1);
        controller.stop();
    }

    void pause_at_end()
    {
        audio_player player;
        const pcm_format format{48000, 1};
        QSignalSpy finished(&player, &audio_player::playback_finished);
        QSignalSpy ready(&player, &audio_player::playback_ready);
        player.start_playback(1, format);
        QCOMPARE(ready.count(), 1);

        const auto pause_after_drain = [&]
        {
            auto packet = std::make_shared<audio_packet>();
            packet->data.resize(960);
            player.enqueue_packet(1, packet);
            player.enqueue_packet(1, nullptr);
            // 让 SDL 先播完，模拟暂停请求排在播放器线程的完成通知之前。
            QThread::msleep(120);
            player.pause_feeding(1);
            QTest::qWait(100);
        };
        pause_after_drain();
        QCOMPARE(finished.count(), 0);

        player.handle_seek(1, 0);
        player.resume_feeding(1);
        QTest::qWait(100);
        QCOMPARE(finished.count(), 0);

        pause_after_drain();
        QCOMPARE(finished.count(), 0);
        player.resume_feeding(1);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 1000);
        QCOMPARE(finished.first().first().toLongLong(), 1);
        QTest::qWait(100);
        QCOMPARE(finished.count(), 1);
    }

    void pause_before_completion_delivery()
    {
        for (const bool seek_back : {false, true})
        {
            playback_controller controller;
            QSignalSpy progress(&controller, &playback_controller::progress_updated);
            QSignalSpy finished(&controller, &playback_controller::playback_finished);
            QSignalSpy sought(&controller, &playback_controller::seek_finished);
            controller.play_file(tone_, 11500);
            QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1500);

            // 阻塞 UI 事件循环，等播放器线程发出完成通知后先处理暂停。
            QThread::msleep(850);
            controller.pause_resume();
            QTest::qWait(100);
            QCOMPARE(finished.count(), 0);
            QVERIFY(controller.is_media_loaded());

            if (seek_back)
            {
                controller.seek(11400);
                QTRY_COMPARE_WITH_TIMEOUT(sought.count(), 1, 1000);
                QVERIFY(sought.first().first().toBool());
                progress.clear();
            }
            controller.pause_resume();
            if (seek_back) QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
            QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 1500);
            QVERIFY(!controller.is_media_loaded());
        }
    }

    void callback_ownership()
    {
        audio_player player;
        const pcm_format format{48000, 1};
        const Qt::HANDLE owner = QThread::currentThreadId();
        std::atomic<Qt::HANDLE> release_thread{nullptr};
        player.start_playback(1, format);
        auto packet = std::shared_ptr<audio_packet>(new audio_packet, [&](audio_packet* value)
        {
            release_thread = QThread::currentThreadId();
            delete value;
        });
        packet->data.resize(960);
        packet->ms = 0;
        player.enqueue_packet(1, packet);
        packet.reset();
        QTRY_VERIFY_WITH_TIMEOUT(release_thread.load() != nullptr, 1000);
        QCOMPARE(release_thread.load(), owner);
        player.stop_playback();
    }

    void stale_errors()
    {
        playback_controller controller;
        controller.play_file(temp_.filePath("missing.wav"));
        // 让错误排入 UI 事件队列，然后切换到有效文件。
        QThread::msleep(50);
        controller.play_file(tone_);
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        QCOMPARE(errors.count(), 0);
        controller.stop();
    }

    void short_packets()
    {
        const QString file = temp_.filePath("short-packets.opus");
        encode({"-i", tone_, "-c:a", "libopus", "-frame_duration", "2.5", "-application", "lowdelay", file});
        playback_controller controller;
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        controller.play_file(file);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
        controller.pause_resume();
        QTest::qWait(300);
        const qint64 paused_position = progress.last().first().toLongLong();
        controller.pause_resume();
        QTRY_VERIFY_WITH_TIMEOUT(progress.last().first().toLongLong() > paused_position, 1000);
        controller.stop();
    }

    void prepared_song_handoff_data()
    {
        QTest::addColumn<int>("frames");
        QTest::addColumn<int>("channels");
        QTest::addColumn<int>("next_rate");
        QTest::addColumn<handoff_action>("action");
        QTest::newRow("short by one") << 24575 << 1 << 48000 << handoff_action::normal;
        QTest::newRow("aligned") << 24576 << 1 << 48000 << handoff_action::normal;
        QTest::newRow("one over") << 24577 << 1 << 48000 << handoff_action::normal;
        QTest::newRow("resampled mono into stereo") << 24577 << 2 << 32000 << handoff_action::normal;
        QTest::newRow("downsampled mono") << 24575 << 1 << 96000 << handoff_action::normal;
        QTest::newRow("busy UI") << 24575 << 1 << 96000 << handoff_action::delay;
        QTest::newRow("replace at end") << 24575 << 1 << 48000 << handoff_action::replace;
    }

    void prepared_song_handoff()
    {
        QFETCH(int, frames);
        QFETCH(int, channels);
        QFETCH(int, next_rate);
        QFETCH(handoff_action, action);
        const auto restore_audio = use_disk_audio();
        const auto pcm = temp_.filePath("handoff.raw");
        qputenv("SDL_DISKAUDIOFILE", QFile::encodeName(pcm));
        const auto first = temp_.filePath("one.wav");
        const auto next = temp_.filePath("two.wav");
        const auto level = channels == 1 ? "0.125" : "0.125|0.125";
        encode({"-f", "lavfi", "-i", QString("aevalsrc=%1:s=48000:d=0.6").arg(level),
                "-af", QString("atrim=end_sample=%1").arg(frames), first});
        encode({"-f", "lavfi", "-i", QString("aevalsrc=-0.25:s=%1:d=0.4").arg(next_rate), "-metadata", "title=Second", next});
        write_file(temp_.filePath("two.lrc"), "[00:00.00]Second");
        playback_controller controller;
        controller.set_volume(100);
        connect(&controller, &playback_controller::playback_started, this, [&](const QString& path)
        {
            controller.set_normalization_gain(path == next ? 0.5F : 1.0F);
        });
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        QSignalSpy started(&controller, &playback_controller::playback_started);
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QSignalSpy lyrics(&controller, &playback_controller::lyrics_updated);
        QSignalSpy metadata(&controller, &playback_controller::metadata_ready);
        controller.play_file(first);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1500);
        lyrics.clear();
        metadata.clear();
        bool replace_next = action == handoff_action::replace;
        connect(&controller, &playback_controller::approaching_end, this, [&]
        {
            if (std::exchange(replace_next, false))
            {
                controller.prepare_next(next);
                return;
            }
            if (action == handoff_action::delay) QThread::msleep(100);
            controller.confirm_next(next, 0.5F);
        });
        controller.prepare_next(replace_next ? first : next);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 2000);
        QCOMPARE(started.count(), 1);
        QVERIFY(lyrics.isEmpty());
        QVERIFY(metadata.isEmpty());

        const auto reopened = temp_.filePath("unexpected.raw");
        qputenv("SDL_DISKAUDIOFILE", QFile::encodeName(reopened));
        QThread::msleep(150);
        controller.play_file(next);
        QThread::msleep(220);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 2000);
        controller.stop();
        QVERIFY(errors.isEmpty());
        QCOMPARE(started.count(), 2);
        QCOMPARE(lyrics.count(), 1);
        const auto lines = lyrics.first().first().value<QList<LyricLine>>();
        QCOMPARE(lines.size(), 1);
        QCOMPARE(lines.first().text, QString("Second"));
        QCOMPARE(metadata.count(), 1);
        const auto tags = metadata.first().first().value<QMap<QString, QString>>();
        QCOMPARE(tags.value("title"), QString("Second"));
        QVERIFY(!QFile::exists(reopened));

        const QByteArray data = read_file(pcm);
        int positive = 0;
        int negative = 0;
        for (qsizetype i = 0; i + 1 < data.size(); i += 2)
        {
            const auto sample = qFromLittleEndian<qint16>(data.constData() + i);
            if (sample == 4096 && negative == 0) ++positive;
            else if (std::abs(sample + 4096) <= (next_rate == 48000 ? 0 : 1)) ++negative;
            else QVERIFY2(sample == 0 && (positive == 0 || negative == 19200 * channels),
                          qPrintable(QString("sample=%1 positive=%2 negative=%3").arg(sample).arg(positive).arg(negative)));
        }
        QCOMPARE(positive, frames * channels);
        QCOMPARE(negative, 19200 * channels);
    }

    void manual_song_switch_data()
    {
        QTest::addColumn<bool>("preload");
        QTest::newRow("direct") << false;
        QTest::newRow("prepared") << true;
    }

    void manual_song_switch()
    {
        QFETCH(bool, preload);
        const auto restore_audio = use_disk_audio();
        const auto pcm = temp_.filePath("manual.raw");
        const auto reopened = temp_.filePath("manual-reopened.raw");
        qputenv("SDL_DISKAUDIOFILE", QFile::encodeName(pcm));
        const auto first = temp_.filePath("manual-first.wav");
        const auto next = temp_.filePath("manual-next.wav");
        encode({"-f", "lavfi", "-i", "aevalsrc=0.125:s=48000:d=1.5", first});
        encode({"-f", "lavfi", "-i", "aevalsrc=-0.25:s=48000:d=0.45", next});
        playback_controller controller;
        controller.set_volume(100);
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        controller.play_file(first);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1500);
        if (preload) controller.prepare_next(next);
        QTest::qWait(150);
        controller.pause_resume();
        qputenv("SDL_DISKAUDIOFILE", QFile::encodeName(reopened));
        controller.play_file(next);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 2000);
        controller.stop();
        QVERIFY(errors.isEmpty());
        QVERIFY(!QFile::exists(reopened));
        const auto data = read_file(pcm);
        int previous = 0;
        int current = 0;
        for (qsizetype i = 0; i + 1 < data.size(); i += 2)
        {
            const auto sample = qFromLittleEndian<qint16>(data.constData() + i);
            if (sample == 4096 && !current) ++previous;
            else if (sample == -8192) ++current;
            else QVERIFY(sample == 0 && (current == 0 || current == 21600));
        }
        QVERIFY(previous > 0 && previous < 72000);
        QCOMPARE(current, 21600);
    }

    void revoke_library_continuation()
    {
        const auto restore_audio = use_disk_audio();
        const auto pcm = temp_.filePath("library-change.raw");
        qputenv("SDL_DISKAUDIOFILE", QFile::encodeName(pcm));
        QStringList paths;
        for (int i = 0; i < 3; ++i)
        {
            paths.append(temp_.filePath(QString("queue-%1.wav").arg(i)));
            const auto input = QString("aevalsrc=%1:s=22050:d=0.9").arg(i == 1 ? "-0.25" : "0.125");
            encode({"-f", "lavfi", "-i", input, paths.last()});
        }
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        auto* controller = window.findChild<playback_controller*>();
        auto* library = window.findChild<music_library_view*>("musicLibraryView");
        window.findChild<player_window*>()->set_playback_mode(playback_mode::Sequential);
        QVERIFY(manager->add_songs_to_library(paths));
        bool removed = false;
        connect(controller, &playback_controller::approaching_end, &window, [&]
        {
            if (!removed) removed = manager->delete_songs_from_library({paths.at(1)});
        });
        QSignalSpy started(controller, &playback_controller::playback_started);
        QSignalSpy finished(controller, &playback_controller::playback_finished);
        emit library->play_requested(paths.first());
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 2, 2500);
        QVERIFY(removed);
        QCOMPARE(started.last().first().toString(), paths.last());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 2000);
        QVERIFY(!controller->is_media_loaded());
        controller->stop();
        const auto data = read_file(pcm);
        QVERIFY(!data.isEmpty());
        for (qsizetype i = 0; i + 1 < data.size(); i += 2)
            QVERIFY(qFromLittleEndian<qint16>(data.constData() + i) >= 0);
    }

    void changed_prepared_song()
    {
        const auto first = temp_.filePath("start.wav");
        const auto next = temp_.filePath("replace.wav");
        encode({"-f", "lavfi", "-i", "sine=sample_rate=48000:duration=0.6", first});
        QVERIFY(QFile::copy(first, next));
        playback_controller controller;
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QSignalSpy errors(&controller, &playback_controller::playback_error);
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        QSignalSpy duration(&controller, &playback_controller::track_info_ready);
        controller.play_file(first);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1500);
        const auto broken = temp_.filePath("broken.wav");
        write_file(broken, "broken");
        controller.prepare_next(broken);
        QTest::qWait(80);
        QVERIFY(errors.isEmpty());
        controller.prepare_next(tone_);
        controller.prepare_next({});
        controller.prepare_next(next);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 2000);
        encode({"-f", "lavfi", "-i", "sine=sample_rate=44100:duration=0.3", next});
        controller.play_file(next);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 2000);
        QCOMPARE(duration.count(), 2);
        QCOMPARE(duration.last().first().toLongLong(), 300);
        QVERIFY(errors.isEmpty());
    }

    void changed_prepared_sidecar_data()
    {
        QTest::addColumn<QString>("file");
        QTest::newRow("lyrics") << QString("next.lrc");
        QTest::newRow("cover") << QString("Cover.png");
        QTest::newRow("new cover") << QString("folder.jpg");
    }

    void changed_prepared_sidecar()
    {
        QFETCH(QString, file);
        QTemporaryDir album;
        QVERIFY(album.isValid());
        const auto first = album.filePath("start.wav");
        const auto next = album.filePath("next.wav");
        const auto sidecar = album.filePath(file);
        encode({"-f", "lavfi", "-i", "sine=sample_rate=44100:duration=0.5", first});
        QVERIFY(QFile::copy(first, next));
        if (file != "folder.jpg") write_file(sidecar, "[00:00.00]Old");
        playback_controller controller;
        QSignalSpy progress(&controller, &playback_controller::progress_updated);
        QSignalSpy finished(&controller, &playback_controller::playback_finished);
        controller.play_file(first);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1500);
        controller.prepare_next(next);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 2000);
        write_file(sidecar, "[00:00.00]New");
        QSignalSpy lyrics(&controller, &playback_controller::lyrics_updated);
        QSignalSpy covers(&controller, &playback_controller::cover_art_ready);
        controller.play_file(next);
        QTRY_VERIFY_WITH_TIMEOUT(!lyrics.isEmpty() && !covers.isEmpty(), 1500);
        if (file.endsWith(".lrc"))
        {
            const auto lines = lyrics.first().first().value<QList<LyricLine>>();
            QCOMPARE(lines.size(), 1);
            QCOMPARE(lines.first().text, QString("New"));
        }
        else QCOMPARE(covers.first().first().toByteArray(), QByteArray("[00:00.00]New"));
    }

    void prepared_resampler_tail()
    {
        const auto path = temp_.filePath("short.wav");
        encode({"-f", "lavfi", "-i", "aevalsrc=-0.25:s=96000:d=0.351", path});
        std::atomic<size_t> samples{0};
        audio_decoder decoder;
        connect(&decoder, &audio_decoder::first_packet_ready, &decoder,
                [&](qint64, const std::shared_ptr<audio_packet>& packet)
                {
                    samples = packet->data.size() / sizeof(qint16);
                }, Qt::DirectConnection);
        decoder.prepare_decoding(1, path, {48000, 1});
        QTRY_VERIFY_WITH_TIMEOUT(samples.load() > 0, 1500);
        QCOMPARE(samples.load(), size_t{16848});
    }

    void prepared_audio_output()
    {
        const auto restore_audio = use_disk_audio();
        audio_player player;
        player.set_volume(100);
        QSignalSpy finished(&player, &audio_player::playback_finished);
        pcm_format format{44100, 1};
        const auto path = [&](int i) { return temp_.filePath(QString("device-%1.raw").arg(i)); };
        const auto samples = [](int i) { return QByteArray(1026, static_cast<char>(i)); };
        player.request_stop(1);
        qputenv("SDL_DISKAUDIOFILE", QFile::encodeName(path(0)));
        player.start_prepared(1, format, std::make_shared<audio_packet>());
        QVERIFY(!QFile::exists(path(0)));
        for (int i = 1; i <= 4; ++i)
        {
            qputenv("SDL_DISKAUDIOFILE", QFile::encodeName(path(i)));
            format = {i < 3 ? 44100 : 48000, i == 4 ? 2 : 1};
            const auto data = samples(i).repeated(format.channels);
            auto packet = std::make_shared<audio_packet>();
            packet->data.assign(data.begin(), data.end());
            player.start_prepared(i + 1, format, packet);
            player.enqueue_packet(i + 1, nullptr);
            QTRY_COMPARE_WITH_TIMEOUT(finished.count(), i, 1500);
            QCOMPARE(finished.last().first().toLongLong(), i + 1);
        }
        player.stop_playback();

        // SDL disk 在打开设备时确定输出文件。相同格式的第二段应紧跟在第一段所在的文件中。
        QVERIFY(!QFile::exists(path(2)));
        for (int i : {1, 3, 4})
        {
            QFile file(path(i));
            QVERIFY(file.open(QIODevice::ReadOnly));
            QByteArray data = file.readAll();
            data.replace(QByteArray(1, '\0'), QByteArray());
            const auto expected = i == 1 ? samples(1) + samples(2) : samples(i).repeated(i == 4 ? 2 : 1);
            QCOMPARE(data, expected);
        }
    }

    void low_volume_audible()
    {
        // disk 驱动把送往设备的采样原样写入文件，可直接检查用户听到的内容。
        const QString output = temp_.filePath("device-output.raw");
        const auto restore_audio = use_disk_audio();
        qputenv("SDL_DISKAUDIOFILE", QFile::encodeName(output));

        const pcm_format format{48000, 1};
        // 满幅锯齿波，包含 S16 的两个极值。
        QByteArray source(4800 * 2, Qt::Uninitialized);
        for (int i = 0; i < 4800; ++i)
        {
            qToLittleEndian<qint16>(static_cast<qint16>(-32768 + (i % 256) * 257), source.data() + i * 2);
        }

        const auto play = [&](int volume, QByteArray& played)
        {
            {
                audio_player player;
                QCOMPARE(QString(SDL_GetCurrentAudioDriver()), QString("disk"));
                QSignalSpy finished(&player, &audio_player::playback_finished);
                player.set_volume(volume);
                player.start_playback(1, format);
                auto packet = std::make_shared<audio_packet>();
                packet->ms = 0;
                packet->data.assign(source.begin(), source.end());
                player.enqueue_packet(1, packet);
                player.enqueue_packet(1, nullptr);
                QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 3000);
            }
            QFile file(output);
            QVERIFY(file.open(QIODevice::ReadOnly));
            played = file.readAll();
            QVERIFY(played.size() >= source.size());
        };
        const auto peak = [](const QByteArray& samples)
        {
            int value = 0;
            for (qsizetype i = 0; i + 1 < samples.size(); i += 2)
            {
                value = qMax(value, qAbs(static_cast<int>(qFromLittleEndian<qint16>(samples.constData() + i))));
            }
            return value;
        };

        int last_peak = 0;
        for (const int volume : {-1, 0, 1, 2, 3, 5, 10, 19, 25, 50, 75, 99, 100, 101})
        {
            QByteArray played;
            play(volume, played);
            if (QTest::currentTestFailed()) return;
            const int actual = peak(played);
            const qint64 v = qBound(0, volume, 100);
            // 用整数算术独立核对三次方增益、四舍五入和饱和边界。
            QCOMPARE(actual, (32768 * v * v * v + 500000) / 1000000);
            QVERIFY(actual >= last_peak);
            if (v >= 3) QVERIFY(actual > 0);
            if (v == 100) QVERIFY(played.contains(source));
            last_peak = actual;
        }
    }

    void real_files()
    {
        const QStringList files = QString::fromUtf8(qgetenv("MUSICPLAYER_TEST_FILES")).split('\n', Qt::SkipEmptyParts);
        if (files.isEmpty())
        {
            QSKIP("未指定 MUSICPLAYER_TEST_FILES，真实文件验证需显式运行");
        }
        playback_controller controller;
        for (const QString& file : files)
        {
            QSignalSpy info(&controller, &playback_controller::track_info_ready);
            QSignalSpy progress(&controller, &playback_controller::progress_updated);
            QSignalSpy seek(&controller, &playback_controller::seek_finished);
            QSignalSpy errors(&controller, &playback_controller::playback_error);
            controller.play_file(file);
            QTRY_COMPARE_WITH_TIMEOUT(info.count(), 1, 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 1000);
            const qint64 duration = info.first().first().toLongLong();
            controller.pause_resume();
            controller.seek(duration / 2);
            QTRY_VERIFY_WITH_TIMEOUT(!seek.isEmpty(), 1000);
            QVERIFY(seek.last().first().toBool());
            controller.pause_resume();
            controller.seek(qMax<qint64>(0, duration - 300));
            QTRY_COMPARE_WITH_TIMEOUT(seek.count(), 2, 1000);
            QCOMPARE(errors.count(), 0);
            qInfo().noquote() << "真实文件完成:" << file << "时长(ms):" << duration;
            controller.stop();
        }
    }

    void real_import()
    {
        const QStringList files = QString::fromUtf8(qgetenv("MUSICPLAYER_IMPORT_FILES")).split('\n', Qt::SkipEmptyParts);
        if (files.isEmpty())
        {
            QSKIP("未指定 MUSICPLAYER_IMPORT_FILES，导入测量需显式运行");
        }
        playlist_manager manager;
        manager.initialize_and_load();
        const qint64 id = manager.get_all_playlists().first().id;
        int ticks = 0;
        QTimer heartbeat;
        heartbeat.setInterval(10);
        connect(&heartbeat, &QTimer::timeout, this, [&] { ++ticks; });
        heartbeat.start();
        QElapsedTimer timer;
        timer.start();
        manager.add_songs_to_playlist(id, files);
        qInfo() << "首次导入文件数:" << files.size() << "耗时(ms):" << timer.elapsed() << "UI 心跳:" << ticks;
        QCOMPARE(manager.get_playlist_by_id(id).songs.size(), files.size());
        timer.restart();
        manager.add_songs_to_playlist(id, files);
        qInfo() << "重复导入耗时(ms):" << timer.elapsed();
        QCOMPARE(manager.get_playlist_by_id(id).songs.size(), files.size());
    }

    void storage_atomicity_data()
    {
        QTest::addColumn<QString>("operation");
        QTest::addColumn<QString>("event");
        QTest::newRow("sort_update") << "sort" << "UPDATE";
        QTest::newRow("copy_insert") << "copy" << "INSERT";
        QTest::newRow("delete_delete") << "delete" << "DELETE";
        QTest::newRow("delete_update") << "delete" << "UPDATE";
        QTest::newRow("move_insert") << "move" << "INSERT";
        QTest::newRow("move_delete") << "move" << "DELETE";
        QTest::newRow("move_update") << "move" << "UPDATE";
        QTest::newRow("new_song_insert") << "new_song" << "INSERT";
    }

    void storage_atomicity()
    {
        QFETCH(QString, operation);
        QFETCH(QString, event);
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        playlist_manager manager;
        manager.initialize_and_load();
        manager.create_new_playlist("目标");
        manager.create_new_playlist("未修改");
        const auto lists = manager.get_all_playlists();
        const qint64 source_id = lists[0].id;
        const qint64 target_id = lists[1].id;
        QStringList paths;
        for (int i = 0; i < 4; ++i)
        {
            const QString path = temp_.filePath(QString("%1-%2.wav").arg(QTest::currentDataTag()).arg(i));
            QVERIFY(QFile::copy(tone_, path));
            paths.append(path);
        }
        manager.add_songs_to_playlist(source_id, paths.mid(0, 3));
        manager.add_songs_to_playlist(target_id, paths.mid(3));
        QMap<qint64, Playlist> desired;
        for (const auto& list : lists)
        {
            desired.insert(list.id, manager.get_playlist_by_id(list.id));
        }
        if (operation == "sort")
        {
            std::reverse(desired[source_id].songs.begin(), desired[source_id].songs.end());
        }
        else if (operation == "copy" || operation == "move")
        {
            desired[target_id].songs.append(desired[source_id].songs[0]);
            desired[target_id].songs.append(desired[source_id].songs[2]);
            if (operation == "move")
            {
                desired[source_id].songs = {desired[source_id].songs[1]};
            }
        }
        else if (operation == "delete")
        {
            desired[source_id].songs = {desired[source_id].songs[1], desired[source_id].songs[2]};
        }
        else
        {
            desired[target_id].songs.append({temp_.filePath("new-unrecorded.wav"), "new-unrecorded.wav"});
        }
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 3000);
        const auto before = database_snapshot();
        QSqlQuery query;
        QString condition;
        if (event == "INSERT")
        {
            condition = QString("NEW.song_id = %1").arg(3);
        }
        else if (event == "DELETE")
        {
            condition = QString("OLD.song_id = %1").arg(operation == "move" ? 3 : 1);
        }
        else
        {
            condition = QString("NEW.playlist_id = %1 AND NEW.position = 0").arg(source_id);
        }
        const QString table = operation == "new_song" ? "Songs" : "PlaylistSongs";
        if (table == "Songs")
        {
            condition = "1";
        }
        QVERIFY(query.exec(QString("CREATE TRIGGER injected_failure BEFORE %1 ON %2 WHEN %3 "
                                   "BEGIN SELECT RAISE(ABORT, 'injected failure'); END").arg(event, table, condition)));
        QSignalSpy changed(&manager, &playlist_manager::songs_changed_in_playlist);
        QSignalSpy updates(&manager, &playlist_manager::library_updated);
        QVERIFY(!manager.save_playlists(desired));
        QCOMPARE(database_snapshot(), before);
        QCOMPARE(changed.count(), 0);
        QCOMPARE(updates.count(), 0);
        QVERIFY(query.exec("DROP TRIGGER injected_failure"));
        QVERIFY(manager.save_playlists(desired));
        QCOMPARE(updates.count(), 1);
        const auto update = updates.first().first().value<library_changes>();
        QCOMPARE(update.added.size(), operation == "new_song" ? 1 : 0);
        QVERIFY(update.memberships && !update.reset);
        for (auto it = desired.constBegin(); it != desired.constEnd(); ++it)
        {
            QCOMPARE(manager.get_playlist_by_id(it.key()).songs, it->songs);
        }
    }

    void storage_minimal_writes_data()
    {
        QTest::addColumn<QString>("operation");
        QTest::newRow("sort") << "sort";
        QTest::newRow("copy") << "copy";
        QTest::newRow("delete") << "delete";
    }

    void storage_minimal_writes()
    {
        QFETCH(QString, operation);
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        playlist_manager manager;
        manager.initialize_and_load();
        manager.create_new_playlist("目标");
        const auto lists = manager.get_all_playlists();
        const qint64 source_id = lists[0].id;
        const qint64 target_id = lists[1].id;
        manager.add_songs_to_playlist(source_id, {tone_, temp_.filePath("missing.wav")});
        manager.add_songs_to_playlist(target_id, {temp_.filePath("other.wav")});
        QMap<qint64, Playlist> desired{{source_id, manager.get_playlist_by_id(source_id)},
                                     {target_id, manager.get_playlist_by_id(target_id)}};
        QStringList forbidden;
        if (operation == "sort")
        {
            std::reverse(desired[source_id].songs.begin(), desired[source_id].songs.end());
            forbidden = {"INSERT", "DELETE"};
        }
        else if (operation == "copy")
        {
            desired[target_id].songs.append(desired[source_id].songs);
            forbidden = {"DELETE", "UPDATE"};
        }
        else
        {
            desired[source_id].songs.removeFirst();
            forbidden = {"INSERT"};
        }
        QSqlQuery query;
        for (const auto& event : forbidden)
        {
            QVERIFY(query.exec(QString("CREATE TRIGGER forbid_%1 BEFORE %1 ON PlaylistSongs "
                                       "BEGIN SELECT RAISE(ABORT, 'unnecessary write'); END").arg(event)));
        }
        QSignalSpy changed(&manager, &playlist_manager::songs_changed_in_playlist);
        QVERIFY(manager.save_playlists(desired));
        for (auto it = desired.constBegin(); it != desired.constEnd(); ++it)
        {
            QCOMPARE(manager.get_playlist_by_id(it.key()).songs, it->songs);
        }
        QCOMPARE(changed.count(), 1);
        QVERIFY(query.exec("SELECT playlist_id, position FROM PlaylistSongs ORDER BY playlist_id, position"));
        qint64 previous_id = -1;
        int position = 0;
        while (query.next())
        {
            if (query.value(0).toLongLong() != previous_id)
            {
                previous_id = query.value(0).toLongLong();
                position = 0;
            }
            QCOMPARE(query.value(1).toInt(), position++);
        }
    }

    void storage_write_failure_data()
    {
        QTest::addColumn<QString>("event");
        QTest::newRow("add") << "INSERT";
        QTest::newRow("remove_playlist") << "DELETE";
        QTest::newRow("rename") << "UPDATE";
    }

    void storage_write_failure()
    {
        QFETCH(QString, event);
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        playlist_manager manager;
        manager.initialize_and_load();
        QVERIFY(manager.create_new_playlist("目标"));
        const qint64 id = manager.get_all_playlists().last().id;
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 3000);
        const auto before = database_snapshot();
        QSqlQuery query;
        const QString table = event == "INSERT" ? "Songs" : "Playlists";
        QVERIFY(query.exec(QString("CREATE TRIGGER reject_write BEFORE %1 ON %2 "
                                   "BEGIN SELECT RAISE(ABORT, 'injected write failure'); END").arg(event, table)));
        QSignalSpy changed(&manager, &playlist_manager::songs_changed_in_playlist);
        QSignalSpy removed(&manager, &playlist_manager::playlist_removed);
        QSignalSpy renamed(&manager, &playlist_manager::playlist_renamed);
        if (event == "INSERT")
        {
            QVERIFY(!manager.add_songs_to_playlist(id, {tone_}));
        }
        else if (event == "DELETE")
        {
            QVERIFY(!manager.delete_playlist(id));
        }
        else
        {
            QVERIFY(!manager.rename_playlist(id, "新名称"));
        }
        QCOMPARE(database_snapshot(), before);
        QCOMPARE(changed.count() + removed.count() + renamed.count(), 0);
    }

    void database_unreadable_notice()
    {
        const QString path = data_file("music_library.db");
        const QByteArray garbage = QByteArray("garbage!").repeated(600);
        write_file(path, garbage);
        save_playback_settings(tone_);
        {
            playlist_window window;
            window.show();
            QTRY_VERIFY(window.findChild<QMessageBox*>("loadErrorWarning") != nullptr);
            auto* warning = window.findChild<QMessageBox*>("loadErrorWarning");
            QVERIFY(warning->isVisible());
            QVERIFY(!warning->isModal());
            QVERIFY2(warning->text().contains("无法读取音乐库数据库"), qPrintable(warning->text()));
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            QCOMPARE(tree->topLevelItemCount(), 0);
            const QString hint = tree->findChild<QLabel*>("listEmptyHintText")->text();
            QVERIFY2(hint.contains("无法读取音乐库数据库"), qPrintable(hint));
            QVERIFY(!tree->findChild<QPushButton*>("listEmptyHintButton")->isVisible());
        }
        compare_playback_settings(tone_);
        QCOMPARE(read_file(path), garbage);
    }

    void playlist_table_unreadable()
    {
        {
            playlist_manager manager;
            manager.initialize_and_load();
            QSqlQuery query;
            QVERIFY(query.exec("ALTER TABLE Playlists RENAME COLUMN name TO broken_name"));
        }
        const QByteArray before = read_file(data_file("music_library.db"));
        save_playback_settings(tone_);
        {
            playlist_window window;
            QTRY_VERIFY(window.findChild<QMessageBox*>("loadErrorWarning") != nullptr);
        }
        compare_playback_settings(tone_);
        QCOMPARE(read_file(data_file("music_library.db")), before);
    }

    void playlist_read_failure()
    {
        // 播放状态中的歌曲只存在于读取失败的歌单里，同样不能清掉。
        save_playback_settings(tone_);
        QList<QVariantList> before;
        const auto run = [](const QString& sql)
        {
            QSqlQuery query;
            QVERIFY2(query.exec(sql), qPrintable(sql));
        };
        {
            playlist_manager manager;
            manager.initialize_and_load();
            const qint64 id = manager.get_all_playlists().first().id;
            QVERIFY(manager.add_songs_to_playlist(id, {tone_, "/missing/b.mp3", "/missing/a.mp3"}));
            QVERIFY(manager.create_new_playlist("目标"));
            QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 2, 3000);
            before = database_snapshot();

            // 只有读取歌单会用到标题，写入仍能成功；读取失败当成空歌单就会清空它。
            run("ALTER TABLE Songs RENAME COLUMN title TO broken_title");
            QVERIFY(!manager.sort_playlist(id));
            QVERIFY(!manager.remove_songs_from_playlist(id, {0}));
            QVERIFY(!manager.save_playlists({{id, manager.get_playlist_by_id(id)}}));
            run("ALTER TABLE Songs RENAME COLUMN broken_title TO title");
            QCOMPARE(database_snapshot(), before);
            run("ALTER TABLE Songs RENAME COLUMN title TO broken_title");
        }
        {
            playlist_window window;
            window.show();
            QTRY_VERIFY(window.findChild<QMessageBox*>("loadErrorWarning") != nullptr);
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            QCOMPARE(tree->topLevelItem(0)->text(0), QString("默认列表 [读取失败]"));

            // 音乐库页同样不能显示成“还是空的”；读取恢复后切回来就能看到歌曲。
            auto* library = window.findChild<music_library_view*>();
            auto* source = window.findChild<playlist_manager*>();
            library->show();
            emit source->library_changed();
            const auto hint_shown = [library]
            {
                const auto labels = library->findChildren<QLabel*>();
                return std::any_of(labels.cbegin(), labels.cend(), [](const QLabel* label) { return label->text().contains("音乐库读取失败"); });
            };
            QVERIFY(hint_shown());
            run("ALTER TABLE Songs RENAME COLUMN broken_title TO title");
            const auto id = source->get_all_playlists().first().id;
            QVERIFY(source->rename_playlist(id, "重试"));
            QCOMPARE(tree->topLevelItem(0)->text(0), QString("重试 [3]"));
            QVERIFY(source->rename_playlist(id, "默认列表"));
            emit source->library_changed();
            QCOMPARE(library->song_paths().size(), 3);
            // 刷新时读取失败，保留已经显示的歌曲。
            run("ALTER TABLE Songs RENAME COLUMN title TO broken_title");
            emit source->library_changed();
            QCOMPARE(library->song_paths().size(), 3);
        }
        compare_playback_settings(tone_);
        run_on_database("ALTER TABLE Songs RENAME COLUMN broken_title TO title");
        playlist_manager manager;
        manager.initialize_and_load();
        QCOMPARE(database_snapshot(), before);
    }

    void playlist_edit_read_failure()
    {
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("目标"));
        const auto lists = manager->get_all_playlists();
        QVERIFY(manager->add_songs_to_playlist(lists.first().id, {tone_, "/missing/a.mp3"}));
        QVERIFY(manager->add_songs_to_playlist(lists.last().id, {"/missing/b.mp3"}));
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 2, 3000);
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        tree->topLevelItem(0)->setExpanded(true);
        tree->topLevelItem(0)->child(0)->setSelected(true);
        const auto before = database_snapshot();

        // macOS 不显示消息框标题，逐项核对用户看到的警告正文。
        const QString library_error = "音乐库读取失败，没有进行任何修改，请稍后重试。";
        const QString playlist_error = "歌单读取失败，没有进行任何修改，请稍后重试。";
        QStringList messages;
        QTimer close_boxes;
        connect(&close_boxes, &QTimer::timeout, &window, [&]
        {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
            {
                messages.append(box->text());
                box->reject();
            }
        });
        close_boxes.start(20);
        QSqlQuery query;
        const auto attempt = [&](const QString& expected, const std::function<void()>& action)
        {
            messages.clear();
            QVERIFY(query.exec("ALTER TABLE Songs RENAME COLUMN title TO broken_title"));
            action();
            const bool shown = QTest::qWaitFor([&] { return !messages.isEmpty(); }, 3000);
            QVERIFY(query.exec("ALTER TABLE Songs RENAME COLUMN broken_title TO title"));
            QVERIFY(shown);
            QCOMPARE(messages, QStringList{expected});
            QCOMPARE(database_snapshot(), before);
        };
        attempt(library_error, [&] { QMetaObject::invokeMethod(&window, "on_cleanup_invalid_action"); });
        if (QTest::currentTestFailed()) return;
        attempt(playlist_error, [&] { QMetaObject::invokeMethod(&window, "on_remove_songs_action"); });
        if (QTest::currentTestFailed()) return;
        attempt(playlist_error, [&]
        {
            const QPoint target = tree->visualItemRect(tree->topLevelItem(1)).center();
            QMetaObject::invokeMethod(&window, "handle_song_drop", Q_ARG(QPoint, target));
        });
        if (QTest::currentTestFailed()) return;
        attempt(playlist_error, [&]
        {
            QMetaObject::invokeMethod(&window, "handle_file_drop", Q_ARG(QList<QUrl>, {QUrl::fromLocalFile(tone_)}), Q_ARG(QPoint, QPoint(5, 5)));
        });
    }

    void migration_existing_backup()
    {
        const QByteArray content = "[PLAYLIST_ID]u\n[PLAYLIST_NAME]旧歌单\n" + tone_.toUtf8() + "\n/missing/usb/a.mp3\n";
        const QString source = data_file("playlists.txt");
        write_file(source, content);
        write_file(source + ".bak", "earlier backup");
        write_file(source + ".bak.1", "another backup");
        for (int i = 0; i < 3; ++i)
        {
            playlist_manager manager;
            manager.initialize_and_load();
            // 暂时访问不到的文件也要导入。
            QCOMPARE(playlist_contents(manager), (QList<QStringList>{{"旧歌单", "tone.wav", "a.mp3"}}));
        }
        QVERIFY(!QFileInfo::exists(source));
        QCOMPARE(read_file(source + ".bak"), QByteArray("earlier backup"));
        QCOMPARE(read_file(source + ".bak.1"), QByteArray("another backup"));
        QCOMPARE(read_file(source + ".bak.2"), content);

        // 备份成功后，用户把旧文件放回来仍可再次导入。
        write_file(source, content);
        playlist_manager manager;
        manager.initialize_and_load();
        QCOMPARE(manager.get_all_playlists().size(), 2);
    }

    void migration_rename_failure()
    {
        const QString source = data_file("playlists.txt");
        const QString directory = QFileInfo(source).path();
        {
            playlist_manager manager;
            manager.initialize_and_load();
        }
        // WAL 文件已存在时，目录只读仍可写数据库，但无法给旧文件改名。
        QSqlDatabase holder = QSqlDatabase::addDatabase("QSQLITE", "holder");
        DEFER(QSqlDatabase::removeDatabase("holder"));
        DEFER(holder = QSqlDatabase());
        holder.setDatabaseName(data_file("music_library.db"));
        QVERIFY(holder.open());
        QVERIFY(QSqlQuery(holder).exec("PRAGMA journal_mode = WAL"));
        QVERIFY(QSqlQuery(holder).exec("CREATE TABLE Holder (id INTEGER)"));
        write_file(source, "[PLAYLIST_ID]u\n[PLAYLIST_NAME]旧歌单\n/missing/a.mp3\n");
        QVERIFY(QFile::setPermissions(directory, QFile::ReadOwner | QFile::ExeOwner));
        DEFER(QFile::setPermissions(directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        if (QFile(directory + "/probe").open(QIODevice::WriteOnly)) QSKIP("当前用户不受目录权限限制");
        for (int i = 0; i < 3; ++i)
        {
            playlist_manager manager;
            manager.initialize_and_load();
            QCOMPARE(playlist_contents(manager), (QList<QStringList>{{"默认列表"}, {"旧歌单", "a.mp3"}}));
            QVERIFY(QFileInfo::exists(source));
        }
        QVERIFY(QFile::setPermissions(directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        playlist_manager manager;
        manager.initialize_and_load();
        QCOMPARE(manager.get_all_playlists().size(), 2);
        QVERIFY(!QFileInfo::exists(source));
        QVERIFY(QFileInfo::exists(source + ".bak"));
    }

    void migration_write_failure()
    {
        const QString source = data_file("playlists.txt");
        const QByteArray content = "[PLAYLIST_ID]1\n[PLAYLIST_NAME]甲\n/missing/a.mp3\n/missing/b.mp3\n"
                                   "[PLAYLIST_ID]2\n[PLAYLIST_NAME]乙\n/missing/c.mp3\n";
        {
            playlist_manager manager;
            manager.initialize_and_load();
        }
        write_file(source, content);
        run_on_database("CREATE TRIGGER reject_song BEFORE INSERT ON Songs WHEN NEW.file_name = 'c.mp3' "
                        "BEGIN SELECT RAISE(ABORT, 'injected write failure'); END");
        {
            playlist_window window;
            QCOMPARE(playlist_contents(*window.findChild<playlist_manager*>()), (QList<QStringList>{{"默认列表"}}));
            QTRY_VERIFY(window.findChild<QMessageBox*>("loadErrorWarning") != nullptr);
            const QString text = window.findChild<QMessageBox*>("loadErrorWarning")->text();
            QVERIFY2(text.contains("旧版歌单导入失败"), qPrintable(text));
        }
        QCOMPARE(read_file(source), content);
        run_on_database("DROP TRIGGER reject_song");
        playlist_manager manager;
        manager.initialize_and_load();
        QCOMPARE(playlist_contents(manager), (QList<QStringList>{{"默认列表"}, {"甲", "a.mp3", "b.mp3"}, {"乙", "c.mp3"}}));
        QVERIFY(!QFileInfo::exists(source));
        QCOMPARE(read_file(source + ".bak"), content);
    }

    void invalid_volume_setting()
    {
        app_settings settings;
        settings.setValue("playback/volume", "abc");
        settings.setValue("playback/unmutedVolume", "abc");
        QCOMPARE(playlist_window().findChild<volume_meter*>()->value(), 80);

        settings.setValue("playback/volume", 0);
        settings.setValue("playback/unmutedVolume", "abc");
        playlist_window window;
        auto* volume = window.findChild<volume_meter*>();
        QCOMPARE(volume->value(), 0);
        window.findChild<QPushButton*>("volumeButton")->click();
        QCOMPARE(volume->value(), 80);
    }

    void large_song_positions()
    {
        playlist_manager manager;
        manager.initialize_and_load();
        const qint64 id = manager.get_all_playlists().first().id;
        QVERIFY(manager.add_songs_to_playlist(id, {"/missing/c.mp3"}));
        QSqlQuery query;
        QVERIFY(query.exec("UPDATE PlaylistSongs SET position = 2147483647"));
        QVERIFY(manager.add_songs_to_playlist(id, {"/missing/a.mp3"}));
        QVERIFY(manager.add_songs_to_playlist(id, {"/missing/b.mp3"}));
        QCOMPARE(playlist_contents(manager).first().mid(1), QStringList({"c.mp3", "a.mp3", "b.mp3"}));

        // 截断成 int 后恰好是 0，会被误认为已在第一位。
        QVERIFY(query.exec("UPDATE PlaylistSongs SET position = 4294967296 WHERE position = 2147483648"));
        QVERIFY(manager.sort_playlist(id));
        QCOMPARE(playlist_contents(manager).first().mid(1), QStringList({"a.mp3", "b.mp3", "c.mp3"}));

        const auto before = database_snapshot();
        QVERIFY(query.exec("UPDATE PlaylistSongs SET position = 9223372036854775807 WHERE position = 2"));
        QVERIFY(!manager.add_songs_to_playlist(id, {"/missing/d.mp3"}));
        QVERIFY(query.exec("UPDATE PlaylistSongs SET position = 2 WHERE position > 2"));
        QCOMPARE(database_snapshot(), before);
    }

    void async_import()
    {
        const QString short_file = temp_.filePath("short-import.wav");
        encode({"-i", tone_, "-t", "0.02", short_file});
        const QByteArray sample = read_file(short_file);
        QVERIFY(!sample.isEmpty());
        QStringList paths;
        for (int i = 0; i < 500; ++i)
        {
            const QString path = temp_.filePath(QString("import-%1.wav").arg(i));
            write_file(path, sample);
            paths.append(path);
        }
        const QString corrupt = temp_.filePath("bad-import.wav");
        QFile file(corrupt);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("not audio");
        file.close();
        paths.append(corrupt);
        paths.append(temp_.filePath("missing-import.wav"));
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        int probes = 0;
        connect(manager->findChild<song_scanner*>(), &song_scanner::songs_scanned, manager,
                [&](const QMap<QString, scanned_song>& values) { probes += static_cast<int>(values.size()); }, Qt::QueuedConnection);
        QVERIFY(manager->add_songs_to_playlist(id, paths));
        QVERIFY(pending_durations() > 0);
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QVERIFY(manager->add_songs_to_playlist(id, paths));
        auto* first = tree->topLevelItem(0)->child(0);
        QSignalSpy removed(tree->model(), &QAbstractItemModel::rowsRemoved);
        QCOMPARE(manager->get_playlist_by_id(id).songs.size(), paths.size());
        QTimer heartbeat;
        int ticks = 0;
        connect(&heartbeat, &QTimer::timeout, this, [&] { ++ticks; });
        heartbeat.start(1);
        QTRY_COMPARE_WITH_TIMEOUT(probes, paths.size(), 5000);
        QTest::qWait(50);
        QCOMPARE(probes, paths.size());
        // 无法打开的文件保持未知时长，留待下次入队重新探测。
        QCOMPARE(pending_durations(), 2);
        QVERIFY(ticks > 0);
        QCOMPARE(tree->topLevelItem(0)->child(0), first);
        QCOMPARE(removed.count(), 0);
        const auto songs = manager->get_playlist_by_id(id).songs;
        for (int i = 0; i < 500; ++i)
        {
            QCOMPARE(songs[i].duration_ms, 20);
        }
        QCOMPARE(songs[500].duration_ms, 0);
        QCOMPARE(songs[501].duration_ms, 0);

        QVERIFY(QFile::copy(short_file, paths.last()));
        QVERIFY(manager->add_songs_to_playlist(id, {}));
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 1, 1000);
        QCOMPARE(manager->get_playlist_by_id(id).songs[501].duration_ms, 20);
    }

    void metadata_removed()
    {
        QSemaphore scanned;
        const QString path = temp_.filePath("replaced.wav");
        playlist_manager manager;
        manager.initialize_and_load();
        const qint64 id = manager.get_all_playlists().first().id;
        int probes = 0;
        connect(manager.findChild<song_scanner*>(), &song_scanner::songs_scanned, &manager,
                [&](const QMap<QString, scanned_song>& values) { probes += static_cast<int>(values.size()); }, Qt::QueuedConnection);
        QSignalSpy updates(&manager, &playlist_manager::songs_scanned);
        QVERIFY(manager.add_songs_to_playlist(id, {tone_, temp_.filePath("removed-missing.wav")}));
        QVERIFY(manager.delete_songs_from_library({tone_, temp_.filePath("removed-missing.wav")}));
        QTRY_COMPARE_WITH_TIMEOUT(probes, 2, 1000);
        QCOMPARE(updates.count(), 0);
        QSqlQuery query("SELECT COUNT(*) FROM Songs WHERE duration_ms IS NOT NULL");
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 0);
        query.finish();
        QVERIFY(manager.add_songs_to_playlist(id, {tone_}));
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 1000);
        QVERIFY(manager.get_playlist_by_id(id).songs.first().duration_ms > 0);

        // 旧文件已读完，界面还未接收结果时，同一路径被删除并重新导入。
        QTRY_COMPARE_WITH_TIMEOUT(updates.count(), 1, 1000);
        QVERIFY(QFile::copy(tone_, path));
        const QString replacement = temp_.filePath("replacement.wav");
        encode({"-i", tone_, "-t", "0.1", replacement});
        auto* scanner = manager.findChild<song_scanner*>();
        connect(scanner, &song_scanner::songs_scanned, scanner,
                [&](const QMap<QString, scanned_song>& songs) { if (songs.contains(path)) scanned.release(); },
                Qt::DirectConnection);
        QVERIFY(manager.add_songs_to_playlist(id, {path}));
        QVERIFY(scanned.tryAcquire(1, 3000));
        QVERIFY(manager.delete_songs_from_library({path}));
        QVERIFY(QFile::remove(path));
        QVERIFY(QFile::rename(replacement, path));
        QVERIFY(manager.add_songs_to_playlist(id, {path}));
        QTRY_COMPARE_WITH_TIMEOUT(updates.count(), 2, 3000);
        QCOMPARE(manager.get_playlist_by_id(id).songs.last().duration_ms, 100);
    }

    void library_only_scan()
    {
        // 只导入音乐库、不在任何歌单中的歌曲也要扫描出时长。
        playlist_manager manager;
        manager.initialize_and_load();
        const QString path = temp_.filePath("library-only.wav");
        QVERIFY(QFile::copy(tone_, path));
        std::optional<track_id> scanned;
        connect(&manager, &playlist_manager::library_updated, &manager, [&](const library_changes& update)
        {
            if (update.tags.contains(path)) scanned = update.tags.value(path).id;
        });
        QVERIFY(manager.add_songs_to_library({path}));
        QTRY_VERIFY_WITH_TIMEOUT(scanned.has_value(), 3000);
        QCOMPARE(*scanned, manager.get_library_songs().first().id);
        QTRY_VERIFY_WITH_TIMEOUT(manager.get_library_songs().size() == 1 && manager.get_library_songs().first().song.duration_ms > 0, 3000);
    }

    void song_tags_scanned()
    {
        const QString tagged = temp_.filePath("tagged.mp3");
        encode({"-i", tone_, "-t", "1", "-metadata", "title=夜曲", "-metadata", "artist=周杰伦", "-metadata", "album=十一月的萧邦", tagged});
        const QString plain = temp_.filePath("plain.wav");
        QVERIFY(QFile::copy(tone_, plain));
        const auto song_of = [](const QList<LibrarySong>& songs, const QString& path)
        {
            for (const auto& entry : songs)
            {
                if (entry.song.file_path == path) return entry.song;
            }
            return Song{};
        };
        const auto unscanned = []
        {
            QSqlQuery query("SELECT COUNT(*) FROM Songs WHERE duration_ms IS NULL OR title IS NULL");
            return query.next() ? query.value(0).toInt() : -1;
        };
        {
            playlist_manager manager;
            manager.initialize_and_load();
            QVERIFY(manager.add_songs_to_library({tagged, plain}));
            QTRY_COMPARE_WITH_TIMEOUT(unscanned(), 0, 3000);
            const Song song = song_of(manager.get_library_songs(), tagged);
            QCOMPARE(song.title, QString("夜曲"));
            QCOMPARE(song.artist, QString("周杰伦"));
            QCOMPARE(song.album, QString("十一月的萧邦"));
            // 没有标签的文件记为已扫描，不会每次启动都重扫。
            QCOMPARE(song_of(manager.get_library_songs(), plain).artist, QString());
            // 模拟升级前只扫描过时长的老数据库。
            QSqlQuery reset;
            QVERIFY(reset.exec("UPDATE Songs SET title = NULL, artist = NULL, album = NULL"));
        }
        playlist_manager manager;
        manager.initialize_and_load();
        QTRY_COMPARE_WITH_TIMEOUT(unscanned(), 0, 3000);
        QCOMPARE(song_of(manager.get_library_songs(), tagged).artist, QString("周杰伦"));
    }

    // 文件被其他工具改过标签或换成新文件后，可以重新读取；找不到的文件保留原有信息。
    void library_rescan()
    {
        const QString changed = temp_.filePath("changed.mp3");
        const QString removed = temp_.filePath("removed.mp3");
        encode({"-i", tone_, "-t", "1", "-metadata", "title=旧歌名", "-metadata", "artist=旧歌手", changed});
        QVERIFY(QFile::copy(changed, removed));
        playlist_manager manager;
        manager.initialize_and_load();
        QVERIFY(manager.add_songs_to_library({changed, removed}));
        const auto song_of = [&](const QString& path)
        {
            for (const auto& entry : manager.get_library_songs())
            {
                if (entry.song.file_path == path) return entry.song;
            }
            return Song{};
        };
        QTRY_COMPARE_WITH_TIMEOUT(song_of(changed).artist, QString("旧歌手"), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(song_of(removed).artist, QString("旧歌手"), 3000);
        const qint64 old_duration = song_of(changed).duration_ms;
        QVERIFY(QFile::remove(changed));
        QVERIFY(QFile::remove(removed));
        encode({"-i", tone_, "-t", "2", "-metadata", "title=新歌名", "-metadata", "artist=新歌手", "-metadata", "album=新专辑", changed});

        QVERIFY(manager.rescan_library());
        QTRY_COMPARE_WITH_TIMEOUT(song_of(changed).title, QString("新歌名"), 3000);
        QCOMPARE(song_of(changed).artist, QString("新歌手"));
        QCOMPARE(song_of(changed).album, QString("新专辑"));
        QVERIFY(song_of(changed).duration_ms > old_duration);
        QCOMPARE(song_of(removed).title, QString("旧歌名"));
        QVERIFY(song_of(removed).duration_ms > 0);
    }

    void metadata_update_failure()
    {
        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const auto original = qgetenv("XDG_DATA_HOME");
            qputenv("XDG_DATA_HOME", dir.path().toUtf8());
            DEFER(qputenv("XDG_DATA_HOME", original));
            database_manager db;
            QVERIFY(db.initialize());
            QVERIFY(db.add_songs_to_library({tone_}));
            QVERIFY(QSqlQuery().exec("UPDATE Songs SET title = NULL, duration_ms = 7000"));
            QMap<QString, scanned_song> updated;
            connect(&db, &database_manager::scan_finished, this,
                    [&](const QStringList&, const QMap<QString, scanned_song>& saved) { updated = saved; });
            db.save_scan_results({tone_}, {{tone_, {2000, "补扫", {}, {}}}});
            QTRY_COMPARE_WITH_TIMEOUT(updated.size(), 1, 1000);
            QCOMPARE(updated.value(tone_).duration_ms, 7000);
            QCOMPARE(updated.value(tone_).duration_ms, db.get_library_songs().first().song.duration_ms);
        }
        playlist_manager manager;
        manager.initialize_and_load();
        const qint64 id = manager.get_all_playlists().first().id;
        QStringList paths;
        for (int i = 0; i < 4; ++i)
        {
            const QString path = temp_.filePath(QString("duration-%1.wav").arg(i));
            QVERIFY(QFile::copy(tone_, path));
            paths.append(path);
        }
        QSqlQuery query;
        QVERIFY(query.exec("CREATE TRIGGER reject_duration BEFORE UPDATE OF duration_ms ON Songs "
                           "WHEN NEW.file_path LIKE '%duration-2.wav' "
                           "BEGIN SELECT RAISE(ABORT, 'injected duration failure'); END"));
        int probes = 0;
        connect(manager.findChild<song_scanner*>(), &song_scanner::songs_scanned, &manager,
                [&](const QMap<QString, scanned_song>& values) { probes += static_cast<int>(values.size()); }, Qt::QueuedConnection);
        QSignalSpy updates(&manager, &playlist_manager::songs_scanned);
        QSignalSpy finished(manager.findChild<database_manager*>(), &database_manager::scan_finished);
        QVERIFY(manager.add_songs_to_playlist(id, paths));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 1000);
        QCOMPARE(probes, 4);
        QCOMPARE(pending_durations(), 4);
        QCOMPARE(updates.count(), 0);
        QVERIFY(query.exec("DROP TRIGGER reject_duration"));
        QVERIFY(manager.add_songs_to_playlist(id, paths));
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 1000);
        QCOMPARE(manager.get_playlist_by_id(id).songs.size(), 4);
    }

    // 读不出信息的文件只读一次，文件变化后才重新读取。
    void failed_scan_not_repeated()
    {
        playlist_manager manager;
        manager.initialize_and_load();
        const qint64 id = manager.get_all_playlists().first().id;
        const QString broken = temp_.filePath("scan-broken.wav");
        const QString other = temp_.filePath("scan-other.wav");
        QFile file(broken);
        QVERIFY(file.open(QFile::WriteOnly) && file.write("not audio") > 0);
        file.close();
        QVERIFY(QFile::copy(tone_, other));
        QStringList scanned;
        connect(manager.findChild<song_scanner*>(), &song_scanner::songs_scanned, &manager,
                [&](const QMap<QString, scanned_song>& values) { scanned.append(values.keys()); }, Qt::QueuedConnection);
        QVERIFY(manager.add_songs_to_playlist(id, {broken}));
        QTRY_COMPARE_WITH_TIMEOUT(scanned, QStringList{broken}, 3000);
        QVERIFY(manager.add_songs_to_playlist(id, {other}));
        QTRY_COMPARE_WITH_TIMEOUT(scanned, (QStringList{broken, other}), 3000);

        QVERIFY(QFile::remove(broken) && QFile::copy(tone_, broken));
        QVERIFY(manager.add_songs_to_playlist(id, {broken}));
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 3000);
        QCOMPARE(scanned.size(), 3);
    }

    void metadata_scan_shutdown()
    {
        const auto level = spdlog::get_level();
        spdlog::set_level(spdlog::level::off);
        DEFER(spdlog::set_level(level));
        QStringList paths;
        for (int i = 0; i < 5000; ++i)
        {
            paths.append(temp_.filePath(QString("cancel-%1.wav").arg(i)));
        }
        std::atomic<bool> first_batch{false};
        std::atomic<bool> release{false};
        {
            playlist_manager manager;
            manager.initialize_and_load();
            auto* scanner = manager.findChild<song_scanner*>();
            connect(scanner, &song_scanner::songs_scanned, scanner, [&](const QMap<QString, scanned_song>&)
            {
                first_batch = true;
                while (!release)
                {
                    QThread::msleep(1);
                }
            }, Qt::DirectConnection);
            DEFER(release = true);
            const qint64 id = manager.get_all_playlists().first().id;
            QVERIFY(manager.add_songs_to_playlist(id, paths));
            QTRY_VERIFY_WITH_TIMEOUT(first_batch.load(), 1000);
            QVERIFY(pending_durations() > 0);
            release = true;
        }
        QCoreApplication::processEvents();
        database_manager verification;
        QVERIFY(verification.initialize());
        QVERIFY(QSqlDatabase::database().isOpen());
        QSqlQuery query("SELECT COUNT(*) FROM PlaylistSongs");
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), paths.size());
        QVERIFY(pending_durations() > 0);
    }

    void close_without_tray()
    {
        if (QSystemTrayIcon::isSystemTrayAvailable())
        {
            QSKIP("该回归需要没有系统托盘服务的会话");
        }
        QApplication::setWindowIcon(QIcon(":/icons/app_icon.svg"));
        playlist_window window;
        window.show();
        QTest::qWait(50);
        QVERIFY(window.close());
        QVERIFY(!window.isVisible());
    }

    void tray_hint_once()
    {
        if (!QSystemTrayIcon::isSystemTrayAvailable())
        {
            QSKIP("该用例需要系统托盘服务");
        }
        QApplication::setWindowIcon(QIcon(":/icons/app_icon.svg"));
        app_settings().remove("ui/tray_hint_shown");
        const auto visible_balloons = []
        {
            int count = 0;
            for (auto* widget : QApplication::topLevelWidgets())
            {
                if (QByteArray(widget->metaObject()->className()) == "QBalloonTip" && widget->isVisible())
                {
                    ++count;
                }
            }
            return count;
        };
        playlist_window window;
        window.show();
        QTest::qWait(200);
        QVERIFY(!window.close());
        QVERIFY(!window.isVisible());
        QTRY_COMPARE(visible_balloons(), 1);
        QVERIFY(app_settings().value("ui/tray_hint_shown").toBool());
        for (auto* widget : QApplication::topLevelWidgets())
        {
            if (QByteArray(widget->metaObject()->className()) == "QBalloonTip")
            {
                widget->close();
            }
        }
        QTRY_COMPARE(visible_balloons(), 0);

        window.show();
        QTest::qWait(50);
        QVERIFY(!window.close());
        QTest::qWait(300);
        QCOMPARE(visible_balloons(), 0);
    }

    void metadata_path_reuse()
    {
        playlist_manager manager;
        manager.initialize_and_load();
        const qint64 id = manager.get_all_playlists().first().id;
        int probes = 0;
        connect(manager.findChild<song_scanner*>(), &song_scanner::songs_scanned, &manager,
                [&](const QMap<QString, scanned_song>& values) { probes += static_cast<int>(values.size()); }, Qt::QueuedConnection);
        QVERIFY(manager.add_songs_to_playlist(id, {tone_}));
        QVERIFY(manager.remove_songs_from_playlist(id, {0}));
        QVERIFY(manager.add_songs_to_playlist(id, {tone_}));
        QTRY_COMPARE_WITH_TIMEOUT(pending_durations(), 0, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(probes, 1, 1000);
        QCOMPARE(manager.get_playlist_by_id(id).songs.size(), 1);
        QVERIFY(manager.get_playlist_by_id(id).songs.first().duration_ms > 0);
    }

    void playback_failure_limit_data()
    {
        QTest::addColumn<bool>("successful_track");
        QTest::newRow("all_missing") << false;
        QTest::newRow("reset_after_audio") << true;
    }

    void playback_failure_limit()
    {
        QFETCH(bool, successful_track);
        constexpr int kFailureLimit = 5;
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        auto* controller = window.findChild<playback_controller*>();
        const qint64 id = manager->get_all_playlists().first().id;
        QStringList paths;
        for (int i = 0; i < 4; ++i)
        {
            paths.append(temp_.filePath(QString("missing-before-%1.wav").arg(i)));
        }
        if (successful_track)
        {
            paths.append(tone_);
        }
        for (int i = 0; i < kFailureLimit; ++i)
        {
            paths.append(temp_.filePath(QString("missing-after-%1.wav").arg(i)));
        }
        QVERIFY(manager->add_songs_to_playlist(id, paths));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::ListLoop)));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QSignalSpy decode_errors(controller, &playback_controller::playback_error);
        QSignalSpy unavailable(controller, &playback_controller::file_unavailable);
        const auto failures = [&] { return decode_errors.count() + unavailable.count(); };
        QSignalSpy progress(controller, &playback_controller::progress_updated);
        bool stopped_dialog = false;
        QTimer close_dialog;
        connect(&close_dialog, &QTimer::timeout, &window, [&]
        {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
            {
                stopped_dialog = box->text().contains(QString("连续 %1 首").arg(kFailureLimit));
                box->accept();
            }
        });
        close_dialog.start(10);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                                          Q_ARG(playlist_row*, tree->topLevelItem(0)->child(0)), Q_ARG(int, 0)));
        if (successful_track)
        {
            QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty() && progress.last().first().toLongLong() > 0, 1800);
            QCOMPARE(failures(), 4);
            QVERIFY(!stopped_dialog);
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        }
        QTRY_VERIFY_WITH_TIMEOUT(stopped_dialog, 1800);
        const int expected_errors = successful_track ? 4 + kFailureLimit : kFailureLimit;
        QCOMPARE(failures(), expected_errors);
        QVERIFY(!controller->is_media_loaded());
        QTest::qWait(350);
        QCOMPARE(failures(), expected_errors);
    }

    // 播放失败后等待跳歌期间改放别的歌或停止，不再自动跳歌。
    void manual_choice_cancels_skip()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        auto* controller = window.findChild<playback_controller*>();
        const QString other = temp_.filePath("skip-other.wav");
        QVERIFY(QFile::copy(tone_, other));
        QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, {temp_.filePath("skip-missing.wav"), tone_, other}));
        auto* list = window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0);
        const auto play = [&](int index)
        {
            return QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, list->child(index)), Q_ARG(int, 0));
        };
        QSignalSpy started(controller, &playback_controller::playback_started);
        QVERIFY(play(0));
        QVERIFY(play(1));
        QTest::qWait(400);
        QCOMPARE(started.count(), 1);
        QCOMPARE(started.first().first().toString(), tone_);

        QVERIFY(play(0));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
        QTest::qWait(400);
        QCOMPARE(started.count(), 1);

        // 没有别的操作时仍会跳到下一首。
        QVERIFY(play(0));
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 2, 1000);
    }

    // 连续失败的提示打开期间不再跳歌，也不再弹出第二个提示。
    void failure_limit_single_dialog()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        QStringList paths;
        for (int i = 0; i < 5; ++i) paths.append(temp_.filePath(QString("single-dialog-%1.wav").arg(i)));
        QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, paths));
        auto* list = window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0);
        const auto dialogs = [&window]
        {
            int count = 0;
            for (auto* box : window.findChildren<QMessageBox*>()) count += box->text().contains("首歌曲播放失败");
            return count;
        };
        int shown = 0;
        QTimer::singleShot(500, &window, [&]
        {
            shown = dialogs();
            for (auto* box : window.findChildren<QMessageBox*>()) box->close();
        });
        for (int i = 0; i < 5; ++i)
        {
            QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, list->child(i)), Q_ARG(int, 0)));
        }
        QCOMPARE(shown, 1);
        QTest::qWait(300);
        QCOMPARE(dialogs(), 0);
    }

    void shuffle_manual_selection()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        QStringList paths;
        for (int i = 0; i < 6; ++i)
        {
            const QString path = temp_.filePath(QString("manual-%1.wav").arg(i));
            QVERIFY(QFile::copy(tone_, path));
            paths.append(path);
        }
        QVERIFY(manager->add_songs_to_playlist(id, paths));
        auto* list = window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(0);
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::Shuffle)));
        for (int selected : {0, 3, 1, 5})
        {
            auto* chosen = list->child(selected);
            QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, chosen), Q_ARG(int, 0)));
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
            QVERIFY(tree->currentItem() != chosen);
            QVERIFY(QMetaObject::invokeMethod(&window, "on_previous_requested"));
            QCOMPARE(tree->currentItem(), chosen);
        }
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void queue_path_snapshot()
    {
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        const auto paths = manager.paths();
        QVERIFY(paths->ready());
        QSqlQuery q;
        QVERIFY(q.exec("WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<4100) "
                       "INSERT INTO Songs(song_id,file_path,file_name,duration_ms) SELECT i,'/test/'||i,i||'.wav',1000 FROM ids"));
        QVERIFY(q.exec("UPDATE Songs SET file_path='/test/10/音乐/'||song_id WHERE song_id BETWEEN 2049 AND 3072"));
        QVERIFY(q.exec("UPDATE Songs SET file_path='🎵.wav' WHERE song_id=2500"));
        QVERIFY(q.exec("UPDATE Songs SET file_path='/test/10/Ａ.wav' WHERE song_id=2600"));
        emit manager.library_changed();
        QVERIFY(paths->loading());
        QSignalSpy loaded(paths.get(), &track_paths::loaded);
        // 第一份结果尚未发布时又发生了重命名和删除，不能短暂发布过期路径。
        QVERIFY(q.exec("UPDATE Songs SET file_path='/new' WHERE song_id=3"));
        QVERIFY(q.exec("DELETE FROM Songs WHERE song_id=2"));
        library_changes delta;
        delta.renamed.insert("/test/3", "/new");
        delta.removed.append("/test/2");
        emit manager.library_changed(delta);
        QTRY_VERIFY(paths->ready());
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(paths->files().size(), 4099);
        QCOMPARE(paths->files().at(1), "/new");
        QCOMPARE(paths->ids().at(1), 3);
        QVERIFY(!paths->id("/test/3"));
        QVERIFY(paths->path(2).isEmpty());

        QVERIFY(q.exec("UPDATE Songs SET file_path='/next' WHERE song_id=3"));
        QVERIFY(q.exec("DELETE FROM Songs WHERE song_id=4"));
        delta.renamed = {{"/new", "/next"}};
        delta.removed = {"/test/4"};
        emit manager.library_changed(delta);
        QVERIFY(paths->ready());
        QVERIFY(!paths->id("/new"));
        QVERIFY(paths->path(4).isEmpty());
        QCOMPARE(paths->files().size(), 4098);
        QCOMPARE(paths->ids().at(2), 5);

        const auto previous = paths->files();
        QVERIFY(q.exec("UPDATE Songs SET file_path='/目录/录音.wav' WHERE song_id=1026"));
        QVERIFY(q.exec("UPDATE Songs SET file_path='/B' WHERE song_id=1027"));
        library_changes renamed;
        renamed.renamed = {{"/test/1026", "/目录/录音.wav"}, {"/test/1027", "/B"}};
        emit manager.library_changed(renamed);
        QVERIFY(paths->ready());
        QCOMPARE(previous.at(1023), "/test/1026");
        QCOMPARE(previous.at(1024), "/test/1027");
        QCOMPARE(paths->path(1026), QStringLiteral("/目录/录音.wav"));
        QCOMPARE(paths->path(1027), "/B");
        QCOMPARE(paths->path(1028), "/test/1028");

        QVERIFY(q.exec("INSERT INTO Songs(song_id,file_path,file_name,duration_ms) VALUES "
                       "(4101,'/测试/乙','乙.wav',1000),(4102,'/A','A.wav',1000)"));
        library_changes additions;
        additions.added = {4102, 4101};
        emit manager.library_changed(additions);
        QVERIFY(paths->ready());
        QCOMPARE(paths->files().size(), 4100);
        QVERIFY(q.exec("SELECT song_id,file_path FROM Songs ORDER BY song_id"));
        while (q.next())
        {
            const auto id = q.value(0).toLongLong();
            const auto path = q.value(1).toString();
            QCOMPARE(paths->path(id), path);
            QVERIFY(paths->id(path) == id);
        }
        QVERIFY(!paths->id("/a"));

        // 屏蔽主连接中的曲目，验证播放和预加载都能独立使用同一份快照。
        QVERIFY(q.exec("CREATE TEMP TABLE Songs AS SELECT * FROM main.Songs WHERE 0"));
        QVERIFY(!playlist_catalog::read(3));
        playback_queue queue(paths);
        queue.replace_playlist(1, {1, 2, 3, 4, 5});
        queue.select_path("/test/1");
        QCOMPARE(queue.playlist_id(), 1);
        QCOMPARE(queue.next_path(), "/next");
        QCOMPARE(queue.advance(playback_queue::request::next), playback_queue::action::play);
        QCOMPARE(queue.path(), "/next");
        QCOMPARE(queue.next_path(), "/test/5");
        QCOMPARE(queue.advance(playback_queue::request::previous), playback_queue::action::play);
        QCOMPARE(queue.path(), "/test/1");
        QVERIFY(q.exec("DROP TABLE temp.Songs"));
    }

    void queue_transitions()
    {
        using request = playback_queue::request;
        using action = playback_queue::action;
        QStringList songs{"a", "b", "c", "d"};
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        const auto id = manager.get_all_playlists().first().id;
        QVERIFY(manager.add_songs_to_playlist(id, songs));
        QSqlQuery query("SELECT song_id FROM Songs ORDER BY song_id");
        QList<track_id> ids;
        while (query.next()) ids.append(query.value(0).toLongLong());
        QCOMPARE(ids.size(), 4);
        playback_queue queue(manager.paths());
        queue.replace_playlist(id, ids);
        queue.set_mode(playback_mode::Shuffle);
        queue.select_path("b", playback_queue::start::restore);
        QCOMPARE(queue.playlist_id(), id);
        QCOMPARE(queue.advance(request::previous), action::unchanged);
        QVERIFY(queue.resume());
        QCOMPARE(queue.advance(request::next), action::play);
        const auto second = queue.path();
        const auto third = queue.next_path();
        QVERIFY(songs.contains(third));
        QVERIFY(third != second && third != "b");
        QCOMPARE(queue.advance(request::finished), action::play);
        QCOMPARE(queue.path(), third);
        QCOMPARE(queue.advance(request::previous), action::play);
        QCOMPARE(queue.path(), second);

        queue.set_mode(playback_mode::Sequential);
        QVERIFY(manager.remove_songs_from_playlist(id, {0, 1, 2, 3}));
        queue.replace_playlist(id, {});
        queue.select_path("b");
        queue.set_library_order(ids);
        QVERIFY(manager.delete_songs_from_library({"a"}));
        QCOMPARE(queue.next_path(), "c");
        QVERIFY(query.exec("UPDATE Songs SET file_path='renamed' WHERE file_path='b'"));
        QVERIFY(queue.rename_paths({{"b", "renamed"}}));
        QCOMPARE(queue.path(), "renamed");
        QVERIFY(manager.delete_songs_from_library({"c"}));
        QCOMPARE(queue.advance(request::next), action::play);
        QCOMPARE(queue.path(), "d");
        QVERIFY(queue.next_path().isEmpty());
        QCOMPARE(queue.advance(request::next), action::unchanged);
        QCOMPARE(queue.advance(request::finished), action::stop);
    }

    void large_library_queue_restore()
    {
        const auto second = temp_.filePath("library-next.wav");
        const auto manual = temp_.filePath("playlist-choice.wav");
        QVERIFY(QFile::copy(tone_, second));
        QVERIFY(QFile::copy(tone_, manual));
        {
            playlist_manager manager;
            QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
            QVERIFY(manager.add_songs_to_playlist(manager.get_all_playlists().first().id, {manual}));
            QSqlQuery query;
            QVERIFY(query.exec("WITH RECURSIVE ids(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM ids WHERE i<4100) "
                               "INSERT INTO Songs(file_path,file_name,title,artist,album,duration_ms) "
                               "SELECT '/test/'||i,i||'.wav','Z'||i,'Z','Z',12000 FROM ids"));
            QVERIFY(query.prepare("INSERT INTO Songs(file_path,file_name,title,artist,album,duration_ms) "
                                  "VALUES (?, 'a.wav', 'D', 'A', 'A', 12000), (?, 'b.wav', 'B', 'B', 'B', 12000)"));
            query.addBindValue(tone_);
            query.addBindValue(second);
            QVERIFY(query.exec());
        }
        save_playback_settings(tone_);
        app_settings().setValue("library/grouping", "none");
        app_settings().setValue("playback/mode", static_cast<int>(playback_mode::Sequential));
        playlist_window window;
        auto* library = window.findChild<music_library_view*>();
        auto* controller = window.findChild<playback_controller*>();
        QSignalSpy started(controller, &playback_controller::playback_started);
        QCOMPARE(library->model()->rowCount(), 0);
        QCOMPARE(window.findChild<QSlider*>("progressSlider")->value(), 5000);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_play_requested"));
        QCOMPARE(started.size(), 1);
        QCOMPARE(started.first().first().toString(), tone_);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        QCOMPARE(started.size(), 1);
        app_settings().setValue("library/grouping", "artist");
        QTRY_COMPARE(started.size(), 2);
        QCOMPARE(started.last().first().toString(), second);
        QCOMPARE(library->model()->rowCount(), 0);

        emit window.findChild<playlist_manager*>()->library_changed();
        emit library->play_requested(tone_);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        auto* tree = window.findChild<playlist_view*>();
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                                          Q_ARG(playlist_row*, tree->topLevelItem(0)->child(0)), Q_ARG(int, 0)));
        QCOMPARE(started.last().first().toString(), manual);
        QTRY_COMPARE(QThreadPool::globalInstance()->activeThreadCount(), 0);
        QCoreApplication::processEvents();
        QCOMPARE(started.size(), 4);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::ListLoop)));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        QCOMPARE(started.last().first().toString(), manual);
        QCOMPARE(started.size(), 5);

        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->remove_songs_from_playlist(manager->get_all_playlists().first().id, {0}));
        emit manager->library_changed();
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_play_requested"));
        QCOMPARE(started.size(), 5);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
        QTRY_COMPARE(QThreadPool::globalInstance()->activeThreadCount(), 0);
        QCoreApplication::processEvents();
        QCOMPARE(started.size(), 5);
        QVERIFY(!controller->is_media_loaded());
        QVERIFY(QMetaObject::invokeMethod(&window, "on_play_requested"));
        QTRY_COMPARE(started.size(), 6);
        QCOMPARE(started.last().first().toString(), tone_);
    }

    void mode_boundaries()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        const QString second_path = temp_.filePath("second.wav");
        QVERIFY(QFile::copy(tone_, second_path));
        manager->add_songs_to_playlist(id, {tone_, second_path});
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* list = tree->topLevelItem(0);
        auto* first = list->child(0);
        auto* second = list->child(1);
        auto* controller = window.findChild<playback_controller*>();
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::ListLoop)));
        QSignalSpy transitions(controller, &playback_controller::playback_started);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, first), Q_ARG(int, 0)));
        QTRY_COMPARE_WITH_TIMEOUT(transitions.count(), 1, 3000);
        QCOMPARE(transitions.at(0).at(0).toString(), tone_);
        QCOMPARE(tree->currentItem(), first);
        QVERIFY(first->isSelected());
        list->setExpanded(false);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        QTRY_COMPARE_WITH_TIMEOUT(transitions.count(), 2, 3000);
        QCOMPARE(transitions.at(1).at(0).toString(), second_path);
        QCOMPARE(tree->currentItem(), second);
        QVERIFY(second->isSelected());
        QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        QTRY_COMPARE_WITH_TIMEOUT(transitions.count(), 3, 3000);
        QCOMPARE(transitions.at(2).at(0).toString(), tone_);
        QCOMPARE(tree->currentItem(), first);
        QVERIFY(first->isSelected());
        QVERIFY(QMetaObject::invokeMethod(&window, "on_previous_requested"));
        QTRY_COMPARE_WITH_TIMEOUT(transitions.count(), 4, 3000);
        QCOMPARE(transitions.at(3).at(0).toString(), second_path);
        QCOMPARE(tree->currentItem(), second);
        QVERIFY(second->isSelected());
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::SingleLoop)));
        QSignalSpy started(controller, &playback_controller::playback_started);
        QVERIFY(QMetaObject::invokeMethod(&window, "handle_playback_finished"));
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 1, 3000);
        QCOMPARE(started.first().first().toString(), second_path);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::Sequential)));
        QTRY_VERIFY_WITH_TIMEOUT(controller->is_media_loaded(), 3000);
        // 顺序播放到末尾时，手动下一首保持当前播放；只有自然播完才停止。
        QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        QVERIFY(controller->is_media_loaded());
        QCOMPARE(started.count(), 1);
        QCOMPARE(tree->currentItem(), second);
        QVERIFY(QMetaObject::invokeMethod(&window, "handle_playback_finished"));
        QVERIFY(!controller->is_media_loaded());
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void shuffle_history()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const auto playlist = manager->get_all_playlists().first();
        QStringList paths;
        for (int i = 0; i < 8; ++i)
        {
            const QString path = temp_.filePath(QString("song%1.wav").arg(i));
            QVERIFY(QFile::copy(tone_, path));
            paths.append(path);
        }
        manager->add_songs_to_playlist(playlist.id, paths);
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* first = tree->topLevelItem(0)->child(0);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::Shuffle)));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, first), Q_ARG(int, 0)));
        // 每轮“下一首、上一首”必须返回同一首；持续重洗会破坏历史。
        for (int i = 0; i < 6; ++i)
        {
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
            QVERIFY(QMetaObject::invokeMethod(&window, "on_previous_requested"));
            QCOMPARE(tree->currentItem(), first);
        }
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void shuffle_new_round()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        const QString second = temp_.filePath("round-second.wav");
        QVERIFY(QFile::copy(tone_, second));
        QVERIFY(manager->add_songs_to_playlist(id, {tone_, second}));
        auto* controller = window.findChild<playback_controller*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::Shuffle)));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                                          Q_ARG(playlist_row*, tree->topLevelItem(0)->child(0)), Q_ARG(int, 0)));
        QSignalSpy started(controller, &playback_controller::playback_started);
        QString previous = tone_;
        // 两首歌时每一轮重洗都有一半概率把刚播的歌排在新一轮开头。
        for (int i = 0; i < 30; ++i)
        {
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
            QCOMPARE(started.count(), i + 1);
            const QString current = started.last().first().toString();
            QVERIFY(current != previous);
            previous = current;
        }
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void library_playback()
    {
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        QStringList paths;
        for (const char* name : {"queue-1.wav", "queue-2.wav", "queue-3.wav"})
        {
            paths.append(temp_.filePath(name));
            QVERIFY(QFile::copy(tone_, paths.last()));
        }
        {
            playlist_window window;
            auto* manager = window.findChild<playlist_manager*>();
            auto* controller = window.findChild<playback_controller*>();
            auto* library = window.findChild<music_library_view*>("musicLibraryView");
            auto* player = window.findChild<player_window*>();
            QVERIFY(manager->add_songs_to_library(paths));
            QSignalSpy started(controller, &playback_controller::playback_started);
            const auto playing = [&] { return started.isEmpty() ? QString() : started.last().first().toString(); };
            player->set_playback_mode(playback_mode::ListLoop);

            // 未加入歌单的歌曲直接播放，上一首和下一首按音乐库顺序循环。
            emit library->play_requested(paths.at(1));
            QCOMPARE(playing(), paths.at(1));
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
            QCOMPARE(playing(), paths.at(2));
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
            QCOMPARE(playing(), paths.at(0));
            QVERIFY(QMetaObject::invokeMethod(&window, "on_previous_requested"));
            QCOMPARE(playing(), paths.at(2));

            // 顺序播放到末尾：手动下一首不变，自然播完才停止。
            player->set_playback_mode(playback_mode::Sequential);
            const auto count = started.count();
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
            QCOMPARE(started.count(), count);
            QVERIFY(QMetaObject::invokeMethod(&window, "handle_playback_finished"));
            QVERIFY(!controller->is_media_loaded());

            // 随机播放一轮不重复。
            player->set_playback_mode(playback_mode::Shuffle);
            emit library->play_requested(paths.at(0));
            QSet<QString> round{playing()};
            for (int i = 0; i < 2; ++i)
            {
                QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
                round.insert(playing());
            }
            QCOMPARE(round.size(), 3);

            // 从音乐库移除的歌曲不再出现在队列中。
            player->set_playback_mode(playback_mode::ListLoop);
            emit library->play_requested(paths.at(0));
            QVERIFY(manager->delete_songs_from_library({paths.at(1)}));
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
            QCOMPARE(playing(), paths.at(2));

            // 改从歌单播放后不再使用音乐库队列。
            const qint64 id = manager->get_all_playlists().first().id;
            QVERIFY(manager->add_songs_to_playlist(id, {paths.at(0)}));
            emit library->play_requested(paths.at(0));
            QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
            QCOMPARE(playing(), paths.at(0));
            emit library->play_requested(paths.at(2));
            QCOMPARE(playing(), paths.at(2));
        }
        // 重启后恢复未加入歌单的歌曲，点击播放继续。
        playlist_window restored;
        auto* controller = restored.findChild<playback_controller*>();
        QVERIFY(!controller->is_media_loaded());
        QSignalSpy started(controller, &playback_controller::playback_started);
        QVERIFY(QMetaObject::invokeMethod(&restored, "on_play_requested"));
        QCOMPARE(started.count(), 1);
        QCOMPARE(started.first().first().toString(), paths.at(2));
        QVERIFY(QMetaObject::invokeMethod(&restored, "on_stop_requested"));
    }

    void playlist_page_hints()
    {
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* hint = tree->findChild<QWidget*>("listEmptyHint");
        QVERIFY(hint != nullptr);
        auto* text = hint->findChild<QLabel*>("listEmptyHintText");
        auto* action = hint->findChild<QPushButton*>("listEmptyHintButton");
        QVERIFY(hint->isVisible());
        QCOMPARE(action->text(), QString("添加音乐"));
        QTimer close_menu;
        bool menu_opened = false;
        connect(&close_menu, &QTimer::timeout, &window, [&]
        {
            if (auto* menu = QApplication::activePopupWidget())
            {
                menu_opened = true;
                menu->close();
            }
        });
        close_menu.start(10);
        action->click();
        close_menu.stop();
        QVERIFY(menu_opened);

        window.resize(340, 400);
        auto* search_button = window.findChild<QPushButton*>("searchButton");
        search_button->click();
        QTRY_VERIFY(hint->geometry().top() > tree->visualItemRect(tree->topLevelItem(0)).bottom());
        QTRY_VERIFY(!action->isVisible());
        QVERIFY(text->text().contains("拖入音乐"));
        search_button->click();
        window.resize(540, 740);
        QTRY_VERIFY(action->isVisible());

        QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, {tone_}));
        QVERIFY(!hint->isVisible());

        auto* search = window.findChild<QPushButton*>("searchButton");
        auto* edit = window.findChild<QLineEdit*>("songSearchEdit");
        QVERIFY(!edit->isVisible());
        search->click();
        QVERIFY(edit->isVisible());
        edit->setText("没有这首");
        QVERIFY(hint->isVisible());
        QVERIFY(text->text().contains("没有这首"));
        QVERIFY(!action->isVisible());
        search->click();
        QVERIFY(!edit->isVisible());
        QVERIFY(edit->text().isEmpty());
        QVERIFY(!hint->isVisible());

        // 点击分组行的箭头区域切换展开，点击标题不切换。
        auto* group = tree->topLevelItem(0);
        group->setExpanded(false);
        const QRect row = tree->visualItemRect(group);
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, {}, QPoint(row.left() + 10, row.center().y()));
        QVERIFY(group->isExpanded());
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, {}, QPoint(row.left() + 80, row.center().y()));
        QVERIFY(group->isExpanded());
    }

    void remove_playlist()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const auto playlist = manager->get_all_playlists().first();
        manager->create_new_playlist("保留列表");
        manager->add_songs_to_playlist(playlist.id, {tone_});
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* song = tree->topLevelItem(0)->child(0);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, song), Q_ARG(int, 0)));
        auto* controller = window.findChild<playback_controller*>();
        QTRY_VERIFY_WITH_TIMEOUT(controller->is_media_loaded(), 1000);
        manager->delete_playlist(playlist.id);
        QVERIFY(!controller->is_media_loaded());
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void undo_playlist_removal()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const auto id = manager->get_all_playlists().first().id;
        const QStringList paths{"one.wav", "two.wav", "three.wav", "four.wav"};
        QVERIFY(manager->add_songs_to_playlist(id, paths));
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* list = tree->topLevelItem(0);
        list->setExpanded(true);
        tree->setFocus();
        tree->setCurrentItem(list->child(0));
        QTest::keyClick(tree, Qt::Key_Delete);
        tree->setCurrentItem(list->child(0));
        list->child(2)->setSelected(true);
        QTest::keyClick(tree, Qt::Key_Delete);
        QCOMPARE(playlist_paths(manager, id), QStringList{paths[2]});

        QTest::keyClick(&window, Qt::Key_F, Qt::ControlModifier);
        auto* search = window.findChild<QLineEdit*>("songSearchEdit");
        QTest::keyClicks(search, "three");
        QTest::keyClick(search, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(search->text().isEmpty());
        QCOMPARE(playlist_paths(manager, id), QStringList{paths[2]});
        QTest::keyClick(search, Qt::Key_Escape);
        tree->setFocus();
        QTest::keyClick(tree, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(playlist_paths(manager, id), paths.mid(1));
        QCOMPARE(list->childCount(), 3);
        QTest::keyClick(tree, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(playlist_paths(manager, id), paths.mid(1));

        QVERIFY(manager->remove_songs_from_playlist(id, {0, 2}));
        QVERIFY(manager->add_songs_to_playlist(id, {"replacement.wav"}));
        manager->undo_removal();
        QCOMPARE(playlist_paths(manager, id), QStringList({paths[2], "replacement.wav"}));
    }

    void undo_library_removal()
    {
        playlist_manager manager;
        QCOMPARE(manager.initialize_and_load(), library_load_result::loaded);
        const auto first = manager.get_all_playlists().first().id;
        QVERIFY(manager.create_new_playlist("倒序"));
        const auto second = manager.get_all_playlists().last().id;
        const QStringList paths{"first.wav", "second.wav", "third.wav"};
        const QStringList reversed{paths[2], paths[1], paths[0]};
        QVERIFY(manager.add_songs_to_playlist(first, paths));
        QVERIFY(manager.add_songs_to_playlist(second, reversed));
        QSqlQuery query;
        QVERIFY(query.exec("UPDATE Songs SET play_count=42 WHERE file_path='first.wav'"));
        QVERIFY(query.exec("INSERT INTO Measurements SELECT song_id,1,2,3,4,5,6,7,8,x'01',x'02' FROM Songs WHERE file_path='first.wav'"));
        QVERIFY(manager.delete_songs_from_library({paths[0], paths[2]}));
        QCOMPARE(playlist_paths(&manager, first), QStringList{paths[1]});
        QCOMPARE(playlist_paths(&manager, second), QStringList{paths[1]});
        manager.undo_removal();
        QCOMPARE(playlist_paths(&manager, first), paths);
        QCOMPARE(playlist_paths(&manager, second), reversed);
        QVERIFY(query.exec("SELECT play_count FROM Songs JOIN Measurements USING(song_id) WHERE file_path='first.wav' AND fp=x'02'"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 42);
        query.finish();
        QVERIFY(manager.delete_songs_from_library({paths[0], paths[2]}));
        QVERIFY(manager.add_songs_to_library({paths[2]}));
        manager.undo_removal();
        QCOMPARE(manager.get_library_songs().size(), 2);
        QCOMPARE(playlist_paths(&manager, first), QStringList{paths[1]});
        QCOMPARE(playlist_paths(&manager, second), QStringList{paths[1]});
    }

    void remove_song_data()
    {
        QTest::addColumn<int>("prefix");
        QTest::addColumn<bool>("batch");
        QTest::addColumn<bool>("previous");
        for (int n = 0; n <= 4; ++n)
            for (bool batch : {false, true})
                QTest::addRow("%d-%d", n, batch) << n << batch << false;
        QTest::newRow("wrap_previous") << 0 << false << true;
        QTest::newRow("previous_after_batch") << 3 << true << true;
        QTest::newRow("previous_after_removals") << 3 << false << true;
    }

    void remove_song()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const auto playlist = manager->get_all_playlists().first();
        QFETCH(int, prefix);
        QFETCH(bool, batch);
        QFETCH(bool, previous);
        QStringList paths;
        for (int i = 0; i < prefix + (prefix ? 3 : 2); ++i)
        {
            paths << temp_.filePath(QString("remove-%1-%2.wav").arg(QTest::currentDataTag()).arg(i));
            QVERIFY(QFile::copy(tone_, paths.last()));
        }
        QVERIFY(manager->add_songs_to_playlist(playlist.id, paths));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* song = tree->topLevelItem(0)->child(prefix);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, prefix ? playback_mode::Sequential : playback_mode::ListLoop)));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, song), Q_ARG(int, 0)));
        auto* controller = window.findChild<playback_controller*>();
        QTRY_VERIFY_WITH_TIMEOUT(controller->is_media_loaded(), 1000);
        QList<int> removed;
        const int keep = previous && prefix > 0 ? 1 : 0;
        for (int i = prefix; i >= keep; --i) removed << i;
        if (batch)
            QVERIFY(manager->remove_songs_from_playlist(playlist.id, removed));
        else
            for (int i : std::as_const(removed))
                QVERIFY(manager->remove_songs_from_playlist(playlist.id, {i}));
        // 移除正在播放的歌曲不打断播放，前后切歌都从原位置继续。
        QVERIFY(controller->is_media_loaded());
        QSignalSpy started(controller, &playback_controller::playback_started);
        QVERIFY(QMetaObject::invokeMethod(&window, previous ? "on_previous_requested" : "on_next_requested"));
        QCOMPARE(started.count(), 1);
        const auto expected = previous ? (keep ? paths.first() : paths.last()) : paths[prefix + 1];
        QCOMPARE(started.first().first().toString(), expected);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    // Delete 只移除看得见的选中歌曲。
    void delete_ignores_hidden_songs()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const qint64 id = manager->get_all_playlists().first().id;
        const QString other = temp_.filePath("delete-hidden-other.wav");
        QVERIFY(QFile::copy(tone_, other));
        QVERIFY(manager->add_songs_to_playlist(id, {tone_, other}));
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const auto count = [&] { return manager->get_playlist_by_id(id).songs.size(); };
        const auto press_delete = [&](bool expanded)
        {
            tree->topLevelItem(0)->setExpanded(true);
            tree->setCurrentItem(tree->topLevelItem(0)->child(0));
            tree->topLevelItem(0)->setExpanded(expanded);
            tree->setFocus();
            QTest::keyClick(tree, Qt::Key_Delete);
        };
        press_delete(false);
        QCOMPARE(count(), 2);

        // 被搜索过滤掉的歌曲也不移除。
        tree->topLevelItem(0)->setExpanded(true);
        auto* search = window.findChild<QLineEdit*>("songSearchEdit");
        search->setText("delete-hidden-other");
        QVERIFY(tree->topLevelItem(0)->child(0)->isHidden());
        press_delete(true);
        QCOMPARE(count(), 2);
        search->clear();
        auto* first = tree->topLevelItem(0)->child(0);
        auto* second = tree->topLevelItem(0)->child(1);
        tree->setCurrentItem(first);
        search->setText("delete-hidden-other");
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, tree->visualItemRect(second).center());
        search->clear();
        QCOMPARE(tree->selectedItems(), QList<playlist_row*>{second});
        QCOMPARE(tree->currentItem(), second);
        tree->setCurrentItem(first);
        search->setText("delete-hidden-other");
        search->clear();
        QCOMPARE(tree->currentItem(), first);
        QCOMPARE(tree->selectedItems(), QList<playlist_row*>{first});
        search->setText("delete-hidden-other");
        tree->clearSelection();
        search->clear();
        QVERIFY(tree->selectedItems().isEmpty());

        press_delete(true);
        QCOMPARE(count(), 1);
        QCOMPARE(manager->get_playlist_by_id(id).songs.first().file_path, other);
    }

    void move_playing_song()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        QVERIFY(manager->create_new_playlist("目标"));
        const auto lists = manager->get_all_playlists();
        const qint64 source_id = lists.first().id;
        const qint64 target_id = lists.last().id;
        const QString kept = temp_.filePath("move-playing-kept.wav");
        const QString target_song = temp_.filePath("move-playing-target.wav");
        QVERIFY(QFile::copy(tone_, kept));
        QVERIFY(QFile::copy(tone_, target_song));
        QVERIFY(manager->add_songs_to_playlist(source_id, {tone_, kept}));
        QVERIFY(manager->add_songs_to_playlist(target_id, {target_song}));
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        auto* controller = window.findChild<playback_controller*>();
        QVERIFY(QMetaObject::invokeMethod(&window, "on_playback_mode_changed", Q_ARG(playback_mode, playback_mode::ListLoop)));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                                          Q_ARG(playlist_row*, tree->topLevelItem(0)->child(0)), Q_ARG(int, 0)));
        QTRY_VERIFY_WITH_TIMEOUT(controller->is_media_loaded(), 1000);

        QMap<qint64, Playlist> desired{{source_id, manager->get_playlist_by_id(source_id)},
                                     {target_id, manager->get_playlist_by_id(target_id)}};
        desired[target_id].songs.append(desired[source_id].songs.takeFirst());
        QVERIFY(manager->save_playlists(desired));
        QVERIFY(controller->is_media_loaded());

        // 当前歌曲已在目标歌单末尾，列表循环的下一首回到目标歌单开头。
        QSignalSpy started(controller, &playback_controller::playback_started);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested"));
        QCOMPARE(started.count(), 1);
        QCOMPARE(started.first().first().toString(), target_song);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void refresh_nodes()
    {
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        const auto playlist = manager->get_all_playlists().first();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QVERIFY(manager->add_songs_to_playlist(playlist.id, {tone_}));
        const auto list = tree->model()->index(0, 0);
        QPersistentModelIndex old(tree->model()->index(0, 0, list));
        QVERIFY(old.isValid());
        QVERIFY(QMetaObject::invokeMethod(&window, "on_songs_changed", Q_ARG(qint64, playlist.id)));
        QVERIFY(!old.isValid());
        QCOMPARE(tree->model()->rowCount(list), 1);
        QCOMPARE(tree->model()->index(0, 0, list).data(Qt::UserRole).toString(), tone_);
    }

    void playlist_name_retry_data()
    {
        QTest::addColumn<bool>("rename");
        QTest::addColumn<bool>("save_failure");
        QTest::newRow("create_empty") << false << false;
        QTest::newRow("create_save_failure") << false << true;
        QTest::newRow("rename_empty") << true << false;
        QTest::newRow("rename_save_failure") << true << true;
    }

    void playlist_name_retry()
    {
        QFETCH(bool, rename);
        QFETCH(bool, save_failure);
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const QString old_name = manager->get_all_playlists().first().name;
        if (rename)
        {
            QTimer choose;
            connect(&choose, &QTimer::timeout, &window, [&]
            {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (menu == nullptr) return;
                choose.stop();
                for (auto* action : menu->actions())
                {
                    if (action->text() == "重命名") menu->setActiveAction(action);
                }
                QTest::keyClick(menu, Qt::Key_Return);
            });
            choose.start(10);
            QVERIFY(QMetaObject::invokeMethod(&window, "on_song_tree_context_menu_requested",
                                              Q_ARG(QPoint, tree->visualItemRect(tree->topLevelItem(0)).center())));
        }
        else
        {
            QVERIFY(QMetaObject::invokeMethod(&window, "on_create_playlist_action"));
        }
        QSqlQuery query;
        if (save_failure)
        {
            QVERIFY(query.exec(QString("CREATE TRIGGER reject_name BEFORE %1 ON Playlists "
                                       "BEGIN SELECT RAISE(ABORT, 'injected name failure'); END").arg(rename ? "UPDATE" : "INSERT")));
        }

        // 事件经窗口系统分派，点击警告框时由 Qt 决定是否关闭弹出的编辑框。
        const auto click = [](QWidget* top, QWidget* button)
        {
            QTest::mouseClick(top->windowHandle(), Qt::LeftButton, {}, button->mapTo(top, button->rect().center()));
        };
        QStringList warnings;
        QTimer close_warning;
        connect(&close_warning, &QTimer::timeout, &window, [&]
        {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (box == nullptr) return;
            if (warnings.isEmpty() || warnings.last() != box->text()) warnings.append(box->text());
            click(box, box->button(QMessageBox::Ok));
        });
        close_warning.start(50);

        const QString typed = save_failure ? "新名称" : "  ";
        QPointer<quick_editor> editor = qobject_cast<quick_editor*>(QApplication::activePopupWidget());
        QVERIFY(editor != nullptr);
        editor->findChild<QLineEdit*>()->setText(typed);
        click(editor, editor->findChild<QPushButton*>());
        QTRY_VERIFY(editor == nullptr);
        close_warning.stop();
        QCOMPARE(warnings.size(), 1);
        QVERIFY(warnings.first().contains(save_failure ? "磁盘空间" : "不能为空"));
        QCOMPARE(manager->get_all_playlists().size(), 1);
        QCOMPARE(manager->get_all_playlists().first().name, old_name);

        // 关闭提示后重新打开编辑框：保存失败时保留输入的名称，名称为空时恢复原来的名称。
        editor = qobject_cast<quick_editor*>(QApplication::activePopupWidget());
        QVERIFY(editor != nullptr);
        auto* edit = editor->findChild<QLineEdit*>();
        QCOMPARE(edit->text(), save_failure ? typed : rename ? old_name : QString("新建歌单"));
        if (save_failure) QVERIFY(query.exec("DROP TRIGGER reject_name"));
        edit->setText("重试成功");
        QTest::keyClick(edit, Qt::Key_Return);
        QCOMPARE(manager->get_all_playlists().last().name, QString("重试成功"));
        QCOMPARE(manager->get_all_playlists().size(), rename ? 1 : 2);
        QVERIFY(QApplication::activePopupWidget() == nullptr);
    }

    void edit_during_preload()
    {
        const QString first = temp_.filePath("playing.wav");
        const QString removed = temp_.filePath("removed.wav");
        encode({"-f", "lavfi", "-i", "sine=sample_rate=48000:duration=0.9", first});
        QVERIFY(QFile::copy(first, removed));
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        auto* controller = window.findChild<playback_controller*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const auto id = manager->get_all_playlists().first().id;
        QVERIFY(manager->add_songs_to_playlist(id, {first, removed, tone_}));
        QSignalSpy started(controller, &playback_controller::playback_started);
        QSignalSpy progress(controller, &playback_controller::progress_updated);
        QSignalSpy errors(controller, &playback_controller::playback_error);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                                          Q_ARG(playlist_row*, tree->topLevelItem(0)->child(0)), Q_ARG(int, 0)));
        QTRY_VERIFY_WITH_TIMEOUT(progress.count() >= 3, 1500);
        QVERIFY(manager->remove_songs_from_playlist(id, {1}));
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 2, 2000);
        QCOMPARE(started.last().first().toString(), tone_);
        QVERIFY(errors.isEmpty());
    }

    void auto_advance_keeps_selection()
    {
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        QStringList paths;
        for (int i = 0; i < 4; ++i)
        {
            paths.append(temp_.filePath(QString("advance-%1.wav").arg(i)));
            QVERIFY(QFile::copy(tone_, paths.last()));
        }
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        auto* controller = window.findChild<playback_controller*>();
        auto* player = window.findChild<player_window*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const qint64 id = manager->get_all_playlists().first().id;
        QVERIFY(manager->add_songs_to_playlist(id, paths));
        QSignalSpy started(controller, &playback_controller::playback_started);
        const auto selected = [](const playlist_row* list)
        {
            QList<int> rows;
            for (int i = 0; i < list->childCount(); ++i)
            {
                if (list->child(i)->isSelected()) rows.append(i);
            }
            return rows;
        };
        for (const auto mode : {playback_mode::ListLoop, playback_mode::Sequential, playback_mode::Shuffle, playback_mode::SingleLoop})
        {
            player->set_playback_mode(mode);
            auto* list = tree->topLevelItem(0);
            QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, list->child(0)), Q_ARG(int, 0)));
            QCOMPARE(tree->selectedItems(), QList<playlist_row*>{list->child(0)});
            tree->clearSelection();
            tree->setCurrentItem(list->child(3));
            list->child(2)->setSelected(true);
            const auto count = started.count();
            QVERIFY(QMetaObject::invokeMethod(&window, "handle_playback_finished"));
            QCOMPARE(started.count(), count + 1);
            QCOMPARE(tree->currentItem(), list->child(3));
            QCOMPARE(selected(list), QList<int>({2, 3}));
        }

        // 播放失败后自动跳到下一首，同样不改变选择。
        player->set_playback_mode(playback_mode::ListLoop);
        controller->stop();
        QVERIFY(QTest::qWaitFor([&] { return QFile::remove(paths[0]); }, 3000));
        auto* list = tree->topLevelItem(0);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, list->child(0)), Q_ARG(int, 0)));
        tree->clearSelection();
        tree->setCurrentItem(list->child(3));
        list->child(2)->setSelected(true);
        const auto count = started.count();
        QTRY_COMPARE(started.count(), count + 1);
        QCOMPARE(started.last().first().toString(), paths[1]);
        QCOMPARE(selected(list), QList<int>({2, 3}));

        // 自动切歌后按 Delete，移除的是用户选中的歌曲。
        delete window.findChild<QMessageBox*>("missingFileWarning");
        window.activateWindow();
        tree->setFocus();
        QTRY_VERIFY(tree->hasFocus());
        QTest::keyClick(tree, Qt::Key_Delete);
        QCOMPARE(playlist_paths(manager, id), QStringList({paths[0], paths[1]}));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void song_menu_targets_fixed()
    {
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        QStringList paths;
        for (int i = 0; i < 5; ++i)
        {
            paths.append(temp_.filePath(QString("menu-target-%1.wav").arg(i)));
            QVERIFY(QFile::copy(tone_, paths.last()));
        }
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        QVERIFY(manager->create_new_playlist("目标"));
        const qint64 source_id = manager->get_all_playlists().first().id;
        const qint64 target_id = manager->get_all_playlists().last().id;
        QVERIFY(manager->add_songs_to_playlist(source_id, paths));
        window.findChild<player_window*>()->set_playback_mode(playback_mode::ListLoop);
        auto* source = tree->topLevelItem(0);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked", Q_ARG(playlist_row*, source->child(0)), Q_ARG(int, 0)));

        // 菜单打开期间切歌（无论自动还是从托盘手动），操作对象仍是打开菜单时的歌曲。
        const auto finish = [&] { QVERIFY(QMetaObject::invokeMethod(&window, "handle_playback_finished")); };
        const auto next = [&] { QVERIFY(QMetaObject::invokeMethod(&window, "on_next_requested")); };
        choose_song_menu_action(window, source->child(4), "从歌单移除", {}, finish);
        QCOMPARE(playlist_paths(manager, source_id), paths.mid(0, 4));
        choose_song_menu_action(window, source->child(3), "添加到歌单", "目标", next);
        QCOMPARE(playlist_paths(manager, target_id), QStringList{paths[3]});
        source->child(3)->setSelected(false);
        choose_song_menu_action(window, source->child(0), "移动到歌单", "目标", next);
        QCOMPARE(playlist_paths(manager, target_id), QStringList({paths[3], paths[0]}));
        QCOMPARE(playlist_paths(manager, source_id), QStringList({paths[1], paths[2], paths[3]}));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void percent_in_names()
    {
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        const QString song = temp_.filePath("percent.mp3");
        encode({"-i", tone_, "-t", "1", "-metadata", "artist=50%2 歌手", song});
        {
            playlist_window window;
            auto* manager = window.findChild<playlist_manager*>();
            auto* tree = window.findChild<playlist_view*>("songTreeWidget");
            QVERIFY(manager->create_new_playlist("90%2后 %1"));
            QCOMPARE(tree->topLevelItem(1)->text(0), QString("90%2后 %1 [0]"));
            QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().last().id, {song}));
            QCOMPARE(tree->topLevelItem(1)->text(0), QString("90%2后 %1 [1]"));
            QTRY_COMPARE_WITH_TIMEOUT(unscanned_songs(), 0, 3000);
        }
        playlist_window window;
        QCOMPARE(window.findChild<playlist_view*>("songTreeWidget")->topLevelItem(1)->text(0), QString("90%2后 %1 [1]"));
        auto* library = window.findChild<music_library_view*>("musicLibraryView");
        library->set_grouping(music_library_view::grouping::artist);
        DEFER(library->set_grouping(music_library_view::grouping::none));
        QCOMPARE(library->model()->index(0, 0).data().toString(), QString("50%2 歌手 [1]"));
    }

    void missing_file_clears_previous_song()
    {
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        const QString song = temp_.filePath("missing-previous.wav");
        QVERIFY(QFile::copy(tone_, song));
        QFile lyrics_file(temp_.filePath("missing-previous.lrc"));
        QVERIFY(lyrics_file.open(QFile::WriteOnly));
        lyrics_file.write("[00:00.50]上一首的歌词\n");
        lyrics_file.close();
        const QString missing = temp_.filePath("missing-next.wav");

        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        auto* library = window.findChild<music_library_view*>("musicLibraryView");
        auto* lyrics = window.findChild<lyrics_widget*>();
        window.findChild<player_window*>()->set_playback_mode(playback_mode::Sequential);
        window.show();
        window.findChild<QPushButton*>("libraryTabButton")->click();
        // 先从音乐库播放，再从歌单播放。
        for (const bool in_playlist : {false, true})
        {
            if (in_playlist) QVERIFY(manager->add_songs_to_playlist(manager->get_all_playlists().first().id, {song, missing}));
            else QVERIFY(manager->add_songs_to_library({song, missing}));
            emit library->play_requested(song);
            QTRY_VERIFY_WITH_TIMEOUT(lyrics->has_lyrics(), 3000);
            QCOMPARE(playing_paths(library), QStringList{song});
            emit library->play_requested(missing);
            QVERIFY(!lyrics->has_lyrics());
            QCOMPARE(window.findChild<QPushButton*>("lyricsButton")->accessibleName(), QString("无歌词"));
            QCOMPARE(playing_paths(library), QStringList());
            QCOMPARE(playing_paths(window.findChild<playlist_view*>("songTreeWidget")), QStringList());
        }
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void deleted_library_song_not_restored()
    {
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        const auto library_paths = [](const playlist_manager* manager)
        {
            QStringList paths;
            for (const auto& entry : manager->get_library_songs()) paths.append(entry.song.file_path);
            return paths;
        };
        const QString other = temp_.filePath("deleted-other.wav");
        QVERIFY(QFile::copy(tone_, other));
        {
            playlist_window window;
            auto* manager = window.findChild<playlist_manager*>();
            QVERIFY(manager->add_songs_to_library({tone_, other}));
            // 播放次数只更新已有记录，不会把歌曲加回音乐库。
            manager->increment_play_count(tone_);
            manager->increment_play_count(temp_.filePath("never-imported.wav"));
            QCOMPARE(library_paths(manager).size(), 2);
            QSqlQuery counts("SELECT play_count FROM Songs WHERE play_count > 0");
            QVERIFY(counts.next());
            QCOMPARE(counts.value(0).toInt(), 1);
            QVERIFY(!counts.next());
            auto* library = window.findChild<music_library_view*>("musicLibraryView");
            for (int i = 0; i < 4; ++i)
            {
                emit library->play_requested(other);
                emit library->play_requested(tone_);
            }
        }
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        {
            // 快速切歌后马上关闭窗口，重新打开应保留每次点播。
            QSqlQuery counts("SELECT file_path, play_count FROM Songs");
            int rows = 0;
            while (counts.next())
            {
                QCOMPARE(counts.value(1).toInt(), counts.value(0).toString() == tone_ ? 5 : 4);
                ++rows;
            }
            QCOMPARE(rows, 2);
        }
        auto* title = window.findChild<QLabel*>("trackTitleLabel");
        const QString restored_title = title->toolTip();
        // 删除别的歌曲不影响已恢复的歌曲；删除它本身时与歌单中的歌曲一样清除恢复状态。
        QVERIFY(manager->delete_songs_from_library({other}));
        QCOMPARE(title->toolTip(), restored_title);
        QVERIFY(manager->delete_songs_from_library({tone_}));
        QVERIFY(title->toolTip() != restored_title);
        QSignalSpy started(window.findChild<playback_controller*>(), &playback_controller::playback_started);
        QTimer close_box;
        accept_question_boxes(close_box, &window);
        QVERIFY(QMetaObject::invokeMethod(&window, "on_play_requested"));
        QCOMPARE(started.count(), 0);
        QCOMPARE(library_paths(manager), QStringList());

        // 正在播放时删除不打断播放。
        QVERIFY(manager->add_songs_to_library({tone_}));
        emit window.findChild<music_library_view*>("musicLibraryView")->play_requested(tone_);
        QCOMPARE(started.count(), 1);
        QVERIFY(manager->delete_songs_from_library({tone_}));
        auto* controller = window.findChild<playback_controller*>();
        QTRY_VERIFY(controller->is_media_loaded());
        QVERIFY(QMetaObject::invokeMethod(&window, "on_stop_requested"));
    }

    void finish_after_removing_only_song_data()
    {
        QTest::addColumn<playback_mode>("mode");
        QTest::newRow("list_loop") << playback_mode::ListLoop;
        QTest::newRow("shuffle") << playback_mode::Shuffle;
        QTest::newRow("sequential") << playback_mode::Sequential;
    }

    void finish_after_removing_only_song()
    {
        QFETCH(playback_mode, mode);
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        playlist_window window;
        auto* manager = window.findChild<playlist_manager*>();
        auto* controller = window.findChild<playback_controller*>();
        auto* library = window.findChild<music_library_view*>("musicLibraryView");
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const qint64 id = manager->get_all_playlists().first().id;
        window.findChild<player_window*>()->set_playback_mode(mode);
        QVERIFY(manager->add_songs_to_playlist(id, {tone_}));
        QVERIFY(QMetaObject::invokeMethod(&window, "on_tree_item_double_clicked",
                                          Q_ARG(playlist_row*, tree->topLevelItem(0)->child(0)), Q_ARG(int, 0)));
        QTRY_VERIFY_WITH_TIMEOUT(controller->is_media_loaded(), 3000);
        QVERIFY(QMetaObject::invokeMethod(controller, "lyrics_updated", Q_ARG(QList<LyricLine>, QList<LyricLine>({{0, "歌词"}}))));
        QVERIFY(manager->remove_songs_from_playlist(id, {0}));
        QVERIFY(controller->is_media_loaded());
        library->song_paths();
        QCOMPARE(playing_paths(library), QStringList{tone_});
        QTRY_COMPARE(app_settings().value("playback/filePath").toString(), tone_);

        QVERIFY(QMetaObject::invokeMethod(&window, "handle_playback_finished"));
        QVERIFY(!window.findChild<lyrics_widget*>()->has_lyrics());
        QCOMPARE(playing_paths(library), QStringList());
        QTRY_VERIFY(!app_settings().contains("playback/filePath"));
    }

    void last_playlist_kept()
    {
        QTemporaryDir database_dir;
        qputenv("XDG_DATA_HOME", database_dir.path().toUtf8());
        playlist_window window;
        window.show();
        auto* manager = window.findChild<playlist_manager*>();
        auto* tree = window.findChild<playlist_view*>("songTreeWidget");
        const auto delete_enabled = [&]
        {
            QList<bool> enabled;
            QTimer inspect;
            connect(&inspect, &QTimer::timeout, &window, [&]
            {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (menu == nullptr) return;
                for (auto* action : menu->actions())
                {
                    if (action->text().startsWith("删除歌单")) enabled.append(action->isEnabled());
                }
                menu->close();
            });
            inspect.start(10);
            QMetaObject::invokeMethod(&window, "on_song_tree_context_menu_requested",
                                      Q_ARG(QPoint, tree->visualItemRect(tree->topLevelItem(0)).center()));
            return enabled;
        };
        QCOMPARE(delete_enabled(), QList<bool>{false});
        QVERIFY(manager->create_new_playlist("第二个"));
        QCOMPARE(delete_enabled(), QList<bool>{true});
        QVERIFY(manager->delete_playlist(manager->get_all_playlists().last().id));
        QCOMPARE(delete_enabled(), QList<bool>{false});
    }
};

#ifdef main
#error "SDL headers must not redefine the Qt Test main entry point"
#endif

QTEST_MAIN(playback_tests)
#include "playback_tests.moc"
