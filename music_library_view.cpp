#include <QFileInfo>
#include <QHeaderView>
#include <QMenu>
#include <QMap>
#include <QMessageBox>
#include <QSettings>
#include <QShortcut>
#include <QScrollBar>
#include <QTimer>
#include <QThread>
#include <QtConcurrentRun>
#include <QSqlDatabase>
#include <QSharedPointer>
#include <algorithm>

#include "confirm_dialog.h"
#include "list_empty_hint.h"
#include "music_library_view.h"
#include "filtered_selection_model.h"
#include "playlist_manager.h"
#include "playlist_catalog.h"
#include "analysis/library_analysis.h"
#include <QToolTip>
#include "song_delegate.h"

constexpr auto kGroupingSettingKey = "library/grouping";

music_library_view::music_library_view(playlist_manager* manager, QWidget* parent)
    : QTreeView(parent), manager_(manager)
{
    setObjectName("musicLibraryView");
    model_ = new music_library_model(this, manager->tracks());
    setModel(model_);
    setSelectionBehavior(SelectRows);
    filtered_selection_model::install(this, [this] { filtered_selection_.clear(); });
    connect(selectionModel(), &QItemSelectionModel::currentChanged, this, [this] { filtered_current_.clear(); });
    delegate_ = new song_delegate(song_delegate::rows::all_songs, this);
    setItemDelegate(delegate_);
    setUniformRowHeights(true);
    setMouseTracking(true);
    setRootIsDecorated(false);
    setIndentation(0);
    setExpandsOnDoubleClick(false);
    header()->hide();
    header()->setStretchLastSection(false);
    header()->setSectionResizeMode(0, QHeaderView::Stretch);
    header()->setSectionResizeMode(1, QHeaderView::Fixed);
    setColumnWidth(1, 64);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setContextMenuPolicy(Qt::CustomContextMenu);
    empty_hint_ = new list_empty_hint(this);
    connect(empty_hint_, &list_empty_hint::action_clicked, this, &music_library_view::add_requested);

    connect(this, &QTreeView::customContextMenuRequested, this, &music_library_view::show_context_menu);
    const auto toggle = [this](const QModelIndex& item) { setExpanded(item, !isExpanded(item)); };
    const auto play = [this](const QModelIndex& item)
    {
        if (item.isValid() && !model_->hasChildren(item)) emit play_requested(item.data(Qt::UserRole).toString());
    };
    connect(this, &QTreeView::clicked, this, [this, toggle](const QModelIndex& cell)
    {
        const auto item = cell.siblingAtColumn(0);
        if (model_->hasChildren(item)) toggle(item);
    });
    connect(this, &QTreeView::doubleClicked, this, [play](const QModelIndex& cell) { play(cell.siblingAtColumn(0)); });
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter})
    {
        connect(new QShortcut(key, this, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, [this, toggle, play]
        {
            const auto item = currentIndex().siblingAtColumn(0);
            if (!item.isValid()) return;
            if (model_->hasChildren(item)) toggle(item);
            else play(item);
        });
    }
    connect(this, &QTreeView::collapsed, this, [this](const QModelIndex& item) { collapsed_groups_.insert(item.data(Qt::UserRole).toString()); });
    connect(this, &QTreeView::expanded, this, [this](const QModelIndex& item) { collapsed_groups_.remove(item.data(Qt::UserRole).toString()); });
    connect(new QShortcut(QKeySequence::Delete, this, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, &music_library_view::on_delete_action);

    connect(manager_, &playlist_manager::library_updated, this, [this](const library_changes& changes)
    {
        if (changes.reset || reviewing_) return refresh_when_visible();
        // 歌单归属仅在悬停时查询，不改变曲库顺序和搜索结果。
        if (!changes.added.isEmpty() || !changes.removed.isEmpty() || !changes.renamed.isEmpty())
        {
            if (loading_ || dirty_ || !isVisible()) return refresh_when_visible();
            apply_tags();
            bool applied = false;
            update_rows([&] { applied = model_->apply(changes); }, changes.renamed);
            if (!applied) return refresh_when_visible();
            setColumnWidth(1, duration_column_width(this, model_->durations()));
        }
        if (changes.tags.isEmpty()) return;
        if (!loading_ && (dirty_ || !isVisible())) return refresh_when_visible();
        const bool first = pending_tags_.isEmpty();
        pending_tags_.insert(changes.tags);
        if (loading_ || !first) return;
        if (model_->lazy()) QTimer::singleShot(0, this, &music_library_view::apply_tags);
        else apply_tags();
    });

    auto* analysis = manager_->analysis();
    connect(analysis, &library_analysis::updated, this, [this, analysis]
    {
        if (reviewing_ && analysis->groups().isEmpty()) set_review(false);
    });
    connect(analysis, &library_analysis::finished, this, [this, analysis](bool review, const QString& message)
    {
        if (review && isVisible()) set_review(!analysis->groups().isEmpty());
        if (isVisible()) QToolTip::showText(mapToGlobal(rect().center()), message, this);
    });
    loads_.setMaxThreadCount(1);
    grouping_saves_.setMaxThreadCount(1);
    const QString saved = QSettings("MusicPlayer", "MusicPlayer").value(kGroupingSettingKey).toString();
    grouping_ = saved == "artist" ? grouping::artist : saved == "album" ? grouping::album : grouping::none;
    update_row_layout();
}

void music_library_view::set_grouping(grouping mode)
{
    if (mode == grouping_)
    {
        return;
    }
    grouping_ = mode;
    collapsed_groups_.clear();
    auto settings = QSharedPointer<QSettings>::create("MusicPlayer", "MusicPlayer");
    const auto value = mode == grouping::artist ? "artist" : mode == grouping::album ? "album" : "none";
    settings->setValue(kGroupingSettingKey, value);
    // 其他视图立即可读，磁盘同步交给后台线程。
    settings->moveToThread(nullptr);
    grouping_saves_.start([settings = std::move(settings)]
    {
        settings->moveToThread(QThread::currentThread());
        settings->sync();
    });
    if (loading_) reload_ = true;
    else if (dirty_ || model_->lazy())
    {
        dirty_ = true;
        refresh();
    }
    else update_rows([&] { model_->regroup(mode); });
}

void music_library_view::update_row_layout()
{
    using rows = song_delegate::rows;
    const auto mode = model_->mode();
    delegate_->set_layout(mode == grouping::artist ? rows::nested_in_artists : mode == grouping::album ? rows::nested_in_albums : rows::all_songs);
    setIndentation(mode == grouping::none ? 0 : 6);
}

QStringList music_library_view::song_paths()
{
    if (dirty_) refresh(true);
    apply_tags();
    return model_->paths();
}

bool music_library_view::contains_path(const QString& path)
{
    if (dirty_ && !reviewing_) return playlist_catalog::song_id(path).has_value();
    if (dirty_) refresh(true);
    return model_->contains_path(path);
}

void music_library_view::set_playing_path(const QString& file_path)
{
    model_->set_playing_path(file_path);
}

void music_library_view::showEvent(QShowEvent* event)
{
    QTreeView::showEvent(event);
    if (dirty_) refresh();
    if (model_->keyword() != filter_) update_rows([&] { model_->filter(filter_); });
}

void music_library_view::resizeEvent(QResizeEvent* event)
{
    QTreeView::resizeEvent(event);
    delegate_->update_row_height(this);
}

void music_library_view::refresh_when_visible()
{
    dirty_ = true;
    if (loading_) reload_ = true;
    else if (isVisible()) refresh();
}

void music_library_view::apply_tags()
{
    if (loading_ || pending_tags_.isEmpty()) return;
    const auto tags = std::exchange(pending_tags_, {});
    update_rows([&] { model_->update_tags(tags); });
    setColumnWidth(1, duration_column_width(this, model_->durations()));
}

void music_library_view::finish_load()
{
    auto* watcher = std::exchange(loading_, nullptr);
    watcher->deleteLater();
    if (std::exchange(reload_, false))
    {
        if (isVisible()) refresh();
        return;
    }
    auto catalog = watcher->resultAt(watcher->future().resultCount() - 1);
    dirty_ = read_failed_ = !catalog;
    if (catalog)
    {
        if (!model_->complete_preview(*catalog)) update_rows([&] { model_->install(std::move(*catalog)); });
        apply_tags();
        setColumnWidth(1, duration_column_width(this, model_->durations()));
    }
    else update_empty_hint();
    if (std::exchange(focus_pending_, false) && isVisible()) focus_first_match();
}

void music_library_view::refresh(bool wait)
{
    if (loading_)
    {
        if (!wait) return;
        if (!reload_)
        {
            loading_->waitForFinished();
            finish_load();
            return;
        }
        loading_->deleteLater();
        loading_ = nullptr;
        reload_ = false;
    }
    pending_tags_.clear();
    const auto file = QSqlDatabase::database().databaseName();
    if (!reviewing_ && !file.isEmpty() && file != ":memory:" && library_catalog::large())
    {
        auto* watcher = new QFutureWatcher<std::shared_ptr<library_catalog>>(this);
        loading_ = watcher;
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher]
        {
            if (loading_ == watcher) finish_load();
        });
        connect(watcher, &QFutureWatcherBase::resultReadyAt, this, [this, watcher](int part)
        {
            if (part || watcher != loading_ || reload_ || !filter_.isEmpty() || !isVisible()) return;
            auto order = watcher->resultAt(part);
            if (!order || order->ids.isEmpty() || !order->rows.isEmpty()) return;
            update_rows([&] { model_->install(std::move(*order)); });
        });
        using result = std::shared_ptr<library_catalog>;
        watcher->setFuture(QtConcurrent::run(&loads_, [file, mode = grouping_, index = model_->snapshot()](QPromise<result>& promise)
        {
            auto catalog = library_catalog::read(file, mode, index, [&](result order) { promise.addResult(std::move(order)); });
            promise.addResult(std::move(catalog));
        }));
        update_empty_hint();
        if (wait)
        {
            watcher->waitForFinished();
            finish_load();
        }
        return;
    }
    bool readable = false;
    auto entries = manager_->get_library_songs(&readable);
    if (reviewing_) entries = manager_->analysis()->review_rows(entries);
    // 读取失败时保留原有显示，下次显示时重试。
    dirty_ = !readable;
    read_failed_ = !readable;
    if (!readable)
    {
        update_empty_hint();
        return;
    }
    update_rows([&] { model_->load(std::move(entries), grouping_, reviewing_); });
    setColumnWidth(1, duration_column_width(this, model_->durations()));
}

void music_library_view::update_rows(const std::function<void()>& change, const QMap<QString, QString>& renamed)
{
    auto selected = selected_paths() + filtered_selection_;
    auto current = currentIndex().isValid() ? currentIndex().siblingAtColumn(0).data(Qt::UserRole).toString() : filtered_current_;
    if (!renamed.isEmpty())
    {
        for (auto& path : selected) path = renamed.value(path, path);
        current = renamed.value(current, current);
    }
    const int scroll = verticalScrollBar()->value();
    change();

    update_row_layout();
    if (model_->mode() != grouping::none)
    {
        const QSignalBlocker blocker(this);
        expandAll();
        for (int i = 0; !collapsed_groups_.isEmpty() && i < model_->rowCount(); ++i)
        {
            const auto group = model_->index(i, 0);
            if (collapsed_groups_.contains(group.data(Qt::UserRole).toString())) collapse(group);
        }
    }
    QItemSelection selection;
    QStringList hidden;
    for (const auto& path : selected)
    {
        const auto first = model_->find_song(path);
        if (!first.isValid())
        {
            if (model_->contains_path(path)) hidden.append(path);
            continue;
        }
        const auto last = first.siblingAtColumn(1);
        if (!selection.isEmpty() && selection.last().parent() == first.parent() && selection.last().bottom() + 1 == first.row())
            selection.last() = QItemSelectionRange(selection.last().topLeft(), last);
        else selection.select(first, last);
    }
    selectionModel()->select(selection, QItemSelectionModel::Select);
    const auto index = model_->find_song(current);
    if (index.isValid()) selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
    filtered_selection_ = std::move(hidden);
    filtered_current_ = !index.isValid() && model_->contains_path(current) ? current : QString{};
    verticalScrollBar()->setValue(scroll);
    update_empty_hint();
}

void music_library_view::set_filter(const QString& keyword)
{
    const auto filter = keyword.trimmed();
    if (filter_ == filter) return;
    focus_pending_ = false;
    filter_ = filter;
    if (isVisible()) update_rows([&] { model_->filter(filter_); });
}

void music_library_view::update_empty_hint()
{
    if (model_->rowCount() > 0) empty_hint_->hide();
    else if (loading_) empty_hint_->show_message("正在加载音乐库…");
    else if (!model_->empty()) empty_hint_->show_no_match(filter_);
    else if (read_failed_) empty_hint_->show_message("音乐库读取失败，原有数据没有改动");
    else empty_hint_->show_import("音乐库还是空的，添加音乐后会显示在这里");
}

void music_library_view::focus_first_match()
{
    if (loading_ && (!model_->preview() || !filter_.isEmpty()))
    {
        focus_pending_ = true;
        return;
    }
    auto item = model_->index(0, 0);
    if (!item.isValid()) return;
    if (model_->hasChildren(item))
    {
        expand(item);
        item = model_->index(0, 0, item);
    }
    setCurrentIndex(item);
    setFocus();
}

QStringList music_library_view::selected_paths() const
{
    QStringList paths;
    for (const auto& item : selectionModel()->selectedRows())
    {
        if (item.parent().isValid() && !isExpanded(item.parent())) continue;
        paths.append(item.data(Qt::UserRole).toString());
    }
    return paths;
}

void music_library_view::show_context_menu(const QPoint& position)
{
    auto item = indexAt(position).siblingAtColumn(0);
    if (model_->hasChildren(item)) item = {};
    if (item.isValid() && !selectionModel()->isSelected(item)) setCurrentIndex(item);

    QMenu menu(this);
    if (reviewing_)
    {
        if (item.parent().isValid()) add_review_actions(menu, item);
        add_library_tools(menu);
        menu.exec(viewport()->mapToGlobal(position));
        return;
    }
    if (item.isValid())
    {
        const auto path = item.data(Qt::UserRole).toString();
        menu.addAction("播放", this, [this, path] { emit play_requested(path); });
        QMenu* add_menu = menu.addMenu("添加到歌单");
        for (const auto& playlist : manager_->get_all_playlists())
        {
            const qint64 id = playlist.id;
            add_menu->addAction(playlist.name, this, [this, id] { add_selected_to_playlist(id); });
        }
        add_menu->setEnabled(!add_menu->isEmpty());
        menu.addAction("从音乐库移除", this, &music_library_view::on_delete_action);
        menu.addSeparator();
    }
    QMenu* grouping_menu = menu.addMenu("分组方式");
    for (const auto& [mode, label] : {std::pair{grouping::none, "不分组"}, std::pair{grouping::artist, "按歌手"}, std::pair{grouping::album, "按专辑"}})
    {
        QAction* action = grouping_menu->addAction(label, this, [this, mode = mode] { set_grouping(mode); });
        action->setCheckable(true);
        action->setChecked(grouping_ == mode);
    }
    add_library_tools(menu, item.isValid() ? selected_paths() : QStringList{});
    menu.exec(viewport()->mapToGlobal(position));
}

void music_library_view::add_selected_to_playlist(qint64 playlist_id)
{
    const QStringList paths = selected_paths();
    if (paths.isEmpty())
    {
        return;
    }
    const auto existing = playlist_catalog::members(playlist_id, paths);
    if (!existing)
    {
        QMessageBox::warning(this, "读取失败", "歌单读取失败，没有进行任何修改，请稍后重试。");
        return;
    }
    QStringList to_add;
    for (const QString& path : paths)
    {
        if (!existing->contains(path)) to_add.append(path);
    }
    if (to_add.isEmpty())
    {
        QMessageBox::information(this, "已在歌单中", "所选歌曲都已在该歌单中。");
        return;
    }
    if (!manager_->add_songs_to_playlist(playlist_id, to_add))
    {
        warn_save_failed(this, "歌单修改未能保存");
    }
}

void music_library_view::on_delete_action()
{
    if (reviewing_) return;
    const QStringList paths = selected_paths();
    if (paths.isEmpty())
    {
        return;
    }
    if (!confirm_action(this, "从音乐库移除",
            QString("从音乐库移除所选的 %1 首歌曲？\n这些歌曲也会从所有歌单中移除，磁盘文件会保留。").arg(paths.size()), "移除"))
    {
        return;
    }
    if (!manager_->delete_songs_from_library(paths))
    {
        warn_save_failed(this, "音乐库修改未能保存");
    }
}

void music_library_view::on_cleanup_invalid_action()
{
    bool readable = false;
    const QList<LibrarySong> entries = manager_->get_library_songs(&readable);
    if (!readable)
    {
        QMessageBox::warning(this, "读取失败", "音乐库读取失败，没有进行任何修改，请稍后重试。");
        return;
    }
    QStringList missing;
    for (const auto& entry : entries)
    {
        if (!QFileInfo(entry.song.file_path).isFile()) missing.append(entry.song.file_path);
    }
    if (missing.isEmpty())
    {
        QMessageBox::information(this, "清理失效歌曲", "音乐库中没有失效的文件。");
        return;
    }
    if (!confirm_action(this, "清理失效歌曲",
            QString("音乐库中有 %1 个文件已不存在或无法访问，是否从音乐库和所有歌单中移除？").arg(missing.size()), "移除"))
    {
        return;
    }
    if (!manager_->delete_songs_from_library(missing))
    {
        warn_save_failed(this, "音乐库修改未能保存");
    }
}

void music_library_view::set_review(bool on)
{
    if (on == reviewing_) return;
    if (on) saved_grouping_ = grouping_;
    reviewing_ = on;
    emit review_changed(on);
    grouping_ = on ? grouping::album : saved_grouping_;
    refresh_when_visible();
}

void music_library_view::add_library_tools(QMenu& menu, const QStringList& selected)
{
    auto* analysis = manager_->analysis();
    auto* modes = menu.addMenu("响度均衡");
    for (const auto& [mode, name] : {std::pair{normalization::off, "关闭"}, std::pair{normalization::track, "单曲均衡"},
                                    std::pair{normalization::album, "专辑均衡"}})
    {
        auto* action = modes->addAction(name, analysis, [analysis, choice = mode] { analysis->set_mode(choice); });
        action->setCheckable(true);
        action->setChecked(analysis->mode() == mode);
    }
    if (!reviewing_)
    {
        menu.addSeparator();
        menu.addAction("刷新音乐库", manager_, &playlist_manager::refresh_folders)->setShortcut(Qt::Key_F5);
        auto* maintenance = menu.addMenu("音乐库维护");
        if (!selected.isEmpty())
        {
            maintenance->addAction("更新所选歌曲信息", this, [this, selected]
            {
                if (!manager_->rescan_songs(selected)) warn_save_failed(this, "歌曲信息未能更新");
            });
        }
        maintenance->addAction("更新全部歌曲信息", this, [this]
        {
            if (!manager_->rescan_library()) warn_save_failed(this, "歌曲信息未能更新");
        });
        maintenance->addAction("清理失效歌曲", this, &music_library_view::on_cleanup_invalid_action);
    }
    if (analysis->busy())
    {
        menu.addAction("取消分析 " + analysis->progress(), analysis, &library_analysis::cancel);
    }
    else if (reviewing_)
    {
        menu.addAction("返回音乐库", this, [this] { set_review(false); });
    }
    else
    {
        if (!analysis->groups().isEmpty())
            menu.addAction(QString("查看重复歌曲 · %1 组").arg(analysis->groups().size()), this, [this] { set_review(true); });
        menu.addAction("智能去重", analysis, [analysis] { analysis->start(true); });
    }
}

void music_library_view::add_review_actions(QMenu& menu, const QModelIndex& item)
{
    const auto keep = item.data(Qt::UserRole).toString();
    auto* analysis = manager_->analysis();
    menu.addAction("试听此版", this, [this, keep] { emit play_requested(keep); });
    auto* details = menu.addMenu("音质信息");
    const auto info = analysis->cache().value(keep);
    details->addAction(QString("响度 %1 LUFS · 范围 %2 LU").arg(info.loudness).arg(info.range))->setEnabled(false);
    details->addAction(QString("峰值 %1 dBFS · 高频 %2 dBFS").arg(info.peak).arg(info.high))->setEnabled(false);
    if (info.bitrate) details->addAction(QString("%1 kbps").arg(info.bitrate))->setEnabled(false);
    if (info.peak > 0) details->addAction("峰值超限")->setEnabled(false);
    if (info.errors) details->addAction("解码有提示，请检查首尾")->setEnabled(false);
    const auto parent = item.parent();
    for (int i = 0; i < model_->rowCount(parent); ++i)
    {
        if (i == item.row()) continue;
        const auto remove = model_->index(i, 0, parent).data(Qt::UserRole).toString();
        menu.addAction(QString("保留此版，合并版本 %1").arg(i+1), this, [this, analysis, keep, remove]
        {
            const auto text = QString("保留 %1\n合并 %2 的歌单引用？原文件均保留。").arg(keep, remove);
            if (!confirm_action(this, "合并重复歌曲", text, "合并")) return;
            if (!analysis->merge(keep, remove))
                QMessageBox::warning(this, "合并失败", "文件或曲库已变化，或数据库不可写。请重新分析后再试。");
        });
    }
    menu.addSeparator();
}
