#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include "playlist_model.h"
#include <cstdio>

#include "database_manager.h"
#include "log.h"
#include "playlist_manager.h"
#include "playlist_window.h"

static void seed(int rows, int lists)
{
    database_manager db;
    if (!db.initialize()) qFatal("无法初始化临时数据库");
    QSqlQuery query;
    auto run = [&](const QString& sql)
    {
        if (!query.exec(sql)) qFatal("%s", qPrintable(query.lastError().text()));
    };
    // 每张歌单前半部分相同，后半部分各自独有。
    run(QString(R"(
        WITH RECURSIVE ids(i) AS (SELECT 0 UNION ALL SELECT i+1 FROM ids WHERE i+1 < %1)
        INSERT INTO Songs(song_id, file_path, file_name, title, artist, album, duration_ms)
        SELECT i, '/bench/'||i||'.flac', i||'.flac', '第 '||i||' 首歌',
               printf('Artist %03d', i % 1000), '专辑 '||(i/12), (90+i%360)*1000 FROM ids
    )").arg(rows * (lists + 1) / 2));
    for (int i = 0; i < lists; ++i)
    {
        run(QString("INSERT INTO Playlists VALUES(%1, '歌单 %1')").arg(i + 1));
        run(QString("INSERT INTO PlaylistSongs SELECT %1, song_id, song_id FROM Songs "
                    "WHERE song_id < %2 OR song_id BETWEEN %3 AND %4")
                .arg(i + 1).arg(rows / 2).arg((i + 1) * rows / 2).arg((i + 2) * rows / 2 - 1));
    }
}

static int rss_kib()
{
    QFile status("/proc/self/status");
    if (status.open(QIODevice::ReadOnly))
        for (const auto& line : status.readAll().split('\n'))
            if (line.startsWith("VmRSS:")) return line.simplified().split(' ').at(1).toInt();
    qFatal("无法读取进程常驻内存");
}

int main(int argc, char** argv)
{
    QTemporaryDir temp;
    if (!temp.isValid()) qFatal("无法创建临时目录");
    qputenv("XDG_DATA_HOME", temp.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", temp.path().toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("SDL_AUDIODRIVER", "dummy");
    QApplication app(argc, argv);
    spdlog::set_level(spdlog::level::off);
    const QString size = app.arguments().value(1);
    const int lists = size == "overlap" ? 10 : 1;
    const int rows = lists > 1 ? 10000 : size.toInt();
    if (rows != 10000 && rows != 50000 && rows != 100000) qFatal("用法：qt_playlist_benchmark 10000|50000|100000|overlap");
    seed(rows, lists);

    QJsonObject result{{"lists", lists}, {"rows_per_list", rows}};
    QElapsedTimer timer;
    timer.start();
    playlist_window window;
    window.show();
    auto* tree = window.findChild<playlist_view*>("songTreeWidget");
    auto* search = window.findChild<QLineEdit*>("songSearchEdit");
    auto* manager = window.findChild<playlist_manager*>();
    auto finish = [&](const char* metric)
    {
        QApplication::processEvents();
        tree->viewport()->repaint();
        result[metric] = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    };
    finish("startup_ms");
    result["startup_rss_kib"] = rss_kib();
    if (!tree->isVisible() || tree->topLevelItemCount() != lists) qFatal("歌单未显示");
    for (int i = 0; i < lists; ++i)
        if (tree->topLevelItem(i)->childCount() != rows || tree->topLevelItem(i)->isExpanded()) qFatal("初始歌单不符");

    auto* first = tree->topLevelItem(0);
    timer.restart();
    first->setExpanded(true);
    finish("expand_ms");
    if (tree->visualItemRect(first->child(0)).isEmpty() || first->child(0)->text(0) != "第 0 首歌") qFatal("首曲未显示");
    window.findChild<QPushButton*>("searchButton")->click();
    QApplication::processEvents();
    timer.restart();
    search->setText("artist");
    while (tree->playlists()->keyword() != "artist" && timer.elapsed() < 5000) QApplication::processEvents(QEventLoop::WaitForMoreEvents, 10);
    if (tree->playlists()->keyword() != "artist") qFatal("首次筛选未完成");
    finish("broad_ms");
    for (int i = 0; i < lists; ++i)
    {
        auto* list = tree->topLevelItem(i);
        if (!list->isExpanded() || list->isHidden()) qFatal("未展开全部歌单");
        const auto parent = tree->playlists()->index_of(list);
        if (tree->model()->rowCount(parent) != rows) qFatal("宽泛搜索漏掉歌曲");
        for (int j = 0; j < rows; ++j)
            if (playlist_model::entry(tree->model()->index(j, 0, parent)) != list->child(j)) qFatal("宽泛搜索漏掉歌曲");
    }
    timer.restart();
    search->setText("artist 007");
    finish("narrow_ms");
    result["search_rss_kib"] = rss_kib();
    for (int i = 0; i < lists; ++i)
    {
        auto* list = tree->topLevelItem(i);
        if (!list->isExpanded() || list->isHidden()) qFatal("未展开匹配歌单");
        const auto parent = tree->playlists()->index_of(list);
        if (tree->model()->rowCount(parent) != rows / 1000) qFatal("搜索结果不符");
        for (int j = 0; j < rows / 1000; ++j)
            if (playlist_model::entry(tree->model()->index(j, 0, parent)) != list->child(j * 1000 + 7)) qFatal("搜索结果不符");
    }

    // 从扫描结果已写入数据库时的通知开始计时，覆盖扫描期间的过滤和重绘。
    QMap<QString, scanned_song> batch;
    for (int i = 0; i < 64; ++i)
        batch.insert(QString("/bench/%1.flac").arg(i), {3600000, "新标题", "Artist 007", "新专辑"});
    timer.restart();
    emit manager->songs_scanned(batch);
    finish("tags_ms");
    for (int i = 0; i < lists; ++i)
        for (int j = 0; j < 64; ++j)
        {
            auto* item = tree->topLevelItem(i)->child(j);
            if (item->isHidden() || item->text(0) != "新标题" || item->text(1) != "1:00:00") qFatal("标签刷新不符");
        }
    timer.restart();
    search->clear();
    finish("clear_ms");
    for (int i = 0; i < lists; ++i)
    {
        auto* list = tree->topLevelItem(i);
        if (list->isExpanded() != (i == 0) || list->isHidden()) qFatal("未恢复展开状态");
        const auto parent = tree->playlists()->index_of(list);
        if (tree->model()->rowCount(parent) != rows) qFatal("清除搜索后仍有隐藏歌曲");
        for (int j = 0; j < rows; ++j)
            if (playlist_model::entry(tree->model()->index(j, 0, parent)) != list->child(j)) qFatal("清除搜索后仍有隐藏歌曲");
    }
    std::puts(QJsonDocument(result).toJson(QJsonDocument::Compact).constData());
}
