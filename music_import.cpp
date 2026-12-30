#include "music_import.h"
#include "confirm_dialog.h"
#include "folder_sync.h"
#include "playlist_catalog.h"
#include "playlist_manager.h"

#include <QCollator>
#include <algorithm>
#include <QDirIterator>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QMessageBox>
#include <QtConcurrentRun>

namespace music_import
{
namespace
{
void submit(QWidget* parent, playlist_manager* manager, target playlist, const QStringList& paths, bool from_library = false)
{
    if (paths.isEmpty()) return;
    const auto report = [parent, playlist, from_library, total = paths.size()](bool success, qsizetype added)
    {
        if (!success) warn_save_failed(parent, playlist ? "歌单修改未能保存" : "音乐库修改未能保存");
        else if (playlist && !added)
        {
            if (from_library) QMessageBox::information(parent, "已在歌单中", "所选歌曲都已在该歌单中。");
            else QMessageBox::information(parent, "重复歌曲", "选择的歌曲已存在于当前歌单。");
        }
        else if (playlist && !from_library && added < total)
            QMessageBox::information(parent, "已跳过重复歌曲", QString("已添加 %1 首歌曲，跳过 %2 首已存在的歌曲。").arg(added).arg(total - added));
    };
    if (paths.size() > 256)
    {
        // 大批量直接使用事务内实际插入的行数，避免在界面线程提前查重。
        auto* request = new QObject(parent);
        const auto id = playlist ? manager->add_songs_to_playlist_async(*playlist, paths) : manager->add_songs_to_library_async(paths);
        QObject::connect(manager, &playlist_manager::add_songs_finished, request,
                         [request, id, report](quint64 completed, bool success, qsizetype added)
        {
            if (id != completed) return;
            request->deleteLater();
            report(success, added);
        });
        return;
    }
    if (!playlist) return report(manager->add_songs_to_library(paths), paths.size());
    auto known = playlist_catalog::members(*playlist, paths);
    if (!known)
    {
        QMessageBox::warning(parent, "读取失败", "歌单读取失败，没有进行任何修改，请稍后重试。");
        return;
    }
    QStringList unique;
    for (const auto& path : paths)
    {
        if (known->contains(path)) continue;
        known->insert(path, 0);
        unique.append(path);
    }
    report(unique.isEmpty() || manager->add_songs_to_playlist(*playlist, unique), unique.size());
}

struct selection
{
    QStringList folders;
    QStringList files;
};

selection collect(const QList<QUrl>& urls)
{
    selection result;
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    for (const auto& url : urls)
    {
        if (!url.isLocalFile()) continue;
        const QFileInfo info(url.toLocalFile());
        if (info.isDir())
        {
            const auto folder = info.absoluteFilePath();
            result.folders.append(folder);
            const auto start = result.files.size();
            QDirIterator it(folder, kAudioFilePatterns, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) result.files.append(it.next());
            std::sort(result.files.begin() + start, result.files.end(), collator);
        }
        else if (info.isFile() && QDir::match(kAudioFilePatterns, info.fileName()))
            result.files.append(info.absoluteFilePath());
    }
    return result;
}

void scan(QWidget* parent, playlist_manager* manager, target playlist, const QList<QUrl>& urls, const QString& empty)
{
    auto* watcher = new QFutureWatcher<selection>(parent);
    QObject::connect(watcher, &QFutureWatcherBase::finished, manager, [watcher, parent, manager, playlist, empty]
    {
        watcher->deleteLater();
        const auto selected = watcher->result();
        for (const auto& folder : selected.folders) manager->watch_folder(folder);
        if (selected.files.isEmpty()) QMessageBox::information(parent, "没有可添加的音乐", empty);
        else submit(parent, manager, playlist, selected.files);
    });
    watcher->setFuture(QtConcurrent::run(collect, urls));
}
}

void choose_files(QWidget* parent, playlist_manager* manager, target playlist)
{
    const auto title = playlist ? "选择要添加的音乐文件" : "选择要导入音乐库的文件";
    const auto files = QFileDialog::getOpenFileNames(parent, title, {}, QString("音频文件 (%1)").arg(kAudioFilePatterns.join(' ')));
    submit(parent, manager, playlist, files);
}

void choose_folder(QWidget* parent, playlist_manager* manager, target playlist)
{
    const auto folder = QFileDialog::getExistingDirectory(parent, "选择要添加的文件夹");
    if (!folder.isEmpty()) scan(parent, manager, playlist, {QUrl::fromLocalFile(folder)}, "所选文件夹中没有支持的音频文件。");
}

void drop(QWidget* parent, playlist_manager* manager, qint64 playlist, const QList<QUrl>& urls)
{
    scan(parent, manager, playlist, urls, "拖入的文件或文件夹中没有支持的音频文件。");
}

void from_library(QWidget* parent, playlist_manager* manager, qint64 playlist, const QStringList& paths)
{
    submit(parent, manager, playlist, paths, true);
}
}
