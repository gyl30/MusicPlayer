#include <QCollator>
#include <QFileInfo>
#include <QHeaderView>
#include <QMenu>
#include <QMap>
#include <QMessageBox>
#include <QSettings>
#include <QShortcut>
#include <QTreeWidgetItemIterator>
#include <algorithm>

#include "confirm_dialog.h"
#include "list_empty_hint.h"
#include "music_library_view.h"
#include "playlist_manager.h"
#include "analysis/library_analysis.h"
#include <QToolTip>
#include "song_delegate.h"
#include "song_text.h"

constexpr auto kGroupingSettingKey = "library/grouping";

music_library_view::music_library_view(playlist_manager* manager, QWidget* parent) : QTreeWidget(parent), manager_(manager)
{
    setObjectName("musicLibraryView");
    setColumnCount(2);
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

    connect(this, &QTreeWidget::customContextMenuRequested, this, &music_library_view::show_context_menu);
    // 分组节点单击展开或折叠，歌曲双击或回车播放。
    const auto activate = [this](QTreeWidgetItem* item, bool from_click)
    {
        if (item == nullptr) return;
        if (item->childCount() > 0)
        {
            item->setExpanded(!item->isExpanded());
            return;
        }
        if (!from_click) emit play_requested(item->data(0, Qt::UserRole).toString());
    };
    connect(this, &QTreeWidget::itemClicked, this, [activate](QTreeWidgetItem* item, int)
    {
        if (item->childCount() > 0) activate(item, true);
    });
    connect(this, &QTreeWidget::itemDoubleClicked, this, [activate](QTreeWidgetItem* item, int)
    {
        if (item->childCount() == 0) activate(item, false);
    });
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter})
    {
        connect(new QShortcut(key, this, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, [this, activate]
        {
            activate(currentItem(), false);
        });
    }
    connect(this, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* item) { collapsed_groups_.insert(item->data(0, Qt::UserRole).toString()); });
    connect(this, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) { collapsed_groups_.remove(item->data(0, Qt::UserRole).toString()); });
    connect(new QShortcut(QKeySequence::Delete, this, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, &music_library_view::on_delete_action);

    connect(manager_, &playlist_manager::library_changed, this, &music_library_view::refresh_when_visible);
    connect(manager_, &playlist_manager::songs_changed_in_playlist, this, &music_library_view::refresh_when_visible);
    connect(manager_, &playlist_manager::playlist_added, this, &music_library_view::refresh_when_visible);
    connect(manager_, &playlist_manager::playlist_removed, this, &music_library_view::refresh_when_visible);
    connect(manager_, &playlist_manager::playlist_renamed, this, &music_library_view::refresh_when_visible);
    connect(manager_, &playlist_manager::songs_scanned, this, &music_library_view::refresh_when_visible);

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
    QSettings("MusicPlayer", "MusicPlayer").setValue(kGroupingSettingKey, mode == grouping::artist ? "artist" : mode == grouping::album ? "album" : "none");
    update_row_layout();
    refresh();
}

void music_library_view::update_row_layout()
{
    using rows = song_delegate::rows;
    delegate_->set_layout(grouping_ == grouping::artist ? rows::nested_in_artists : grouping_ == grouping::album ? rows::nested_in_albums : rows::all_songs);
    setIndentation(grouping_ == grouping::none ? 0 : 6);
}

QStringList music_library_view::song_paths()
{
    if (dirty_) refresh();
    QStringList paths;
    for (int i = 0; i < topLevelItemCount(); ++i)
    {
        const QTreeWidgetItem* top = topLevelItem(i);
        if (top->childCount() == 0) paths.append(top->data(0, Qt::UserRole).toString());
        for (int j = 0; j < top->childCount(); ++j) paths.append(top->child(j)->data(0, Qt::UserRole).toString());
    }
    return paths;
}

void music_library_view::set_playing_path(const QString& file_path)
{
    if (playing_path_ == file_path) return;
    playing_path_ = file_path;
    for (QTreeWidgetItemIterator it(this, QTreeWidgetItemIterator::NoChildren); *it != nullptr; ++it)
    {
        const bool playing = (*it)->data(0, Qt::UserRole).toString() == playing_path_;
        if ((*it)->data(0, kPlayingRole).toBool() != playing) (*it)->setData(0, kPlayingRole, playing);
    }
    // 标记只存在第 0 列，时长列的高亮需要一并重绘。
    viewport()->update();
}

void music_library_view::showEvent(QShowEvent* event)
{
    QTreeWidget::showEvent(event);
    if (dirty_) refresh();
}

void music_library_view::resizeEvent(QResizeEvent* event)
{
    QTreeWidget::resizeEvent(event);
    delegate_->update_row_height(this);
}

void music_library_view::refresh_when_visible()
{
    dirty_ = true;
    if (isVisible()) refresh();
}

void music_library_view::refresh()
{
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
    const QStringList selected_list = selected_paths();
    const QSet<QString> selected(selected_list.cbegin(), selected_list.cend());
    const QString current = currentItem() != nullptr ? currentItem()->data(0, Qt::UserRole).toString() : QString();

    QList<Song> songs;
    for (const auto& entry : entries) songs.append(entry.song);

    const QString unknown_group = grouping_ == grouping::artist ? QStringLiteral("未知歌手") : QStringLiteral("未知专辑");
    QMap<QString, QTreeWidgetItem*> groups;
    const auto group_item = [&](const Song& song) -> QTreeWidgetItem*
    {
        if (grouping_ == grouping::none) return nullptr;
        const QString name = grouping_ == grouping::artist ? song.artist : song.album;
        const QString key = name.isEmpty() ? unknown_group : name;
        QTreeWidgetItem*& group = groups[key];
        if (group == nullptr)
        {
            group = new QTreeWidgetItem;
            group->setData(0, Qt::UserRole, key);
            group->setFlags(Qt::ItemIsEnabled);
        }
        return group;
    };

    clear();
    QList<QTreeWidgetItem*> rows;
    for (const qsizetype index : sorted_song_order(songs))
    {
        const Song& song = songs[index];
        const QStringList& playlists = entries[index].playlists;
        auto* item = new QTreeWidgetItem;
        const bool available = QFileInfo(song.file_path).isFile();
        set_song_item_text(item, song);
        item->setText(1, available ? format_duration_ms(song.duration_ms) : QStringLiteral("失效"));
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setData(0, Qt::UserRole, song.file_path);
        item->setData(0, kPlayingRole, song.file_path == playing_path_);
        QStringList tip = song_tooltip_lines(song);
        tip.append(playlists.isEmpty() ? QStringLiteral("未加入歌单") : QString("所在歌单：%1").arg(playlists.join("、")));
        if (!available) tip.append(QStringLiteral("文件不存在或无法访问"));
        item->setToolTip(0, tip.join('\n'));
        if (QTreeWidgetItem* group = group_item(song))
        {
            group->addChild(item);
        }
        else
        {
            rows.append(item);
        }
    }

    if (grouping_ != grouping::none)
    {
        QCollator collator;
        collator.setNumericMode(true);
        collator.setCaseSensitivity(Qt::CaseInsensitive);
        QStringList names = groups.keys();
        std::sort(names.begin(), names.end(), [&](const QString& left, const QString& right)
        {
            // 未知分组放在最后。
            if ((left == unknown_group) != (right == unknown_group)) return right == unknown_group;
            return collator.compare(left, right) < 0;
        });
        for (const QString& name : names)
        {
            QTreeWidgetItem* group = groups.value(name);
            group->setText(0, QString("%1 [%2]").arg(name, QString::number(group->childCount())));
            rows.append(group);
        }
    }
    addTopLevelItems(rows);
    update_duration_column_width(this);

    // 逐首选中的耗时随数量平方增长，先合并相邻的行，最后一次选中。
    QItemSelection selection;
    for (int i = 0; i < topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* top = topLevelItem(i);
        if (top->childCount() > 0) top->setExpanded(!collapsed_groups_.contains(top->data(0, Qt::UserRole).toString()));
        const auto restore = [&](QTreeWidgetItem* item)
        {
            const QString path = item->data(0, Qt::UserRole).toString();
            if (selected.contains(path))
            {
                const QModelIndex first = indexFromItem(item, 0);
                const QModelIndex last = indexFromItem(item, columnCount() - 1);
                if (!selection.isEmpty() && selection.last().parent() == first.parent() && selection.last().bottom() + 1 == first.row())
                {
                    selection.last() = QItemSelectionRange(selection.last().topLeft(), last);
                }
                else
                {
                    selection.append(QItemSelectionRange(first, last));
                }
            }
            if (path == current) setCurrentItem(item, 0, QItemSelectionModel::NoUpdate);
        };
        if (top->childCount() == 0) restore(top);
        for (int j = 0; j < top->childCount(); ++j) restore(top->child(j));
    }
    selectionModel()->select(selection, QItemSelectionModel::Select);
    set_filter(filter_);
}

void music_library_view::set_filter(const QString& keyword)
{
    filter_ = keyword.trimmed();
    for (int i = 0; i < topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* top = topLevelItem(i);
        if (top->childCount() == 0)
        {
            top->setHidden(!song_item_matches(top, filter_));
            continue;
        }
        bool any_visible = false;
        for (int j = 0; j < top->childCount(); ++j)
        {
            const bool visible = song_item_matches(top->child(j), filter_);
            top->child(j)->setHidden(!visible);
            any_visible = any_visible || visible;
        }
        if (reviewing_ && any_visible)
            for (int j = 0; j < top->childCount(); ++j) top->child(j)->setHidden(false);
        top->setHidden(!any_visible);
    }
    update_empty_hint();
}

void music_library_view::update_empty_hint()
{
    if (topLevelItemCount() == 0 && read_failed_)
    {
        empty_hint_->show_message("音乐库读取失败，原有数据没有改动");
        return;
    }
    if (topLevelItemCount() == 0)
    {
        empty_hint_->show_import("音乐库还是空的，添加音乐后会显示在这里");
        return;
    }
    for (int i = 0; i < topLevelItemCount(); ++i)
    {
        if (!topLevelItem(i)->isHidden())
        {
            empty_hint_->hide();
            return;
        }
    }
    empty_hint_->show_no_match(filter_);
}

void music_library_view::focus_first_match()
{
    for (int i = 0; i < topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* top = topLevelItem(i);
        if (top->isHidden()) continue;
        QTreeWidgetItem* song = top;
        for (int j = 0; song == top && j < top->childCount(); ++j)
        {
            if (!top->child(j)->isHidden()) song = top->child(j);
        }
        if (song->childCount() > 0) continue;
        if (song->parent() != nullptr) song->parent()->setExpanded(true);
        setCurrentItem(song);
        setFocus();
        return;
    }
}

QStringList music_library_view::selected_paths() const
{
    QStringList paths;
    for (QTreeWidgetItem* item : selectedItems())
    {
        // 分组节点不可选；折叠分组中的歌曲看不到，不参与批量操作。
        const bool collapsed = item->parent() != nullptr && !item->parent()->isExpanded();
        if (!item->isHidden() && !collapsed && item->childCount() == 0) paths.append(item->data(0, Qt::UserRole).toString());
    }
    return paths;
}

void music_library_view::show_context_menu(const QPoint& position)
{
    QTreeWidgetItem* item = itemAt(position);
    if (item != nullptr && item->childCount() > 0)
    {
        item = nullptr;
    }
    if (item != nullptr && !item->isSelected())
    {
        setCurrentItem(item);
    }

    QMenu menu(this);
    if (reviewing_)
    {
        if (item && item->parent()) add_review_actions(menu, item);
        add_library_tools(menu);
        menu.exec(viewport()->mapToGlobal(position));
        return;
    }
    if (item != nullptr)
    {
        const auto path = item->data(0, Qt::UserRole).toString();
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
    add_library_tools(menu, item ? selected_paths() : QStringList{});
    menu.exec(viewport()->mapToGlobal(position));
}

void music_library_view::add_selected_to_playlist(qint64 playlist_id)
{
    const QStringList paths = selected_paths();
    if (paths.isEmpty())
    {
        return;
    }
    QSet<QString> existing;
    for (const auto& song : manager_->get_playlist_by_id(playlist_id).songs)
    {
        existing.insert(song.file_path);
    }
    QStringList to_add;
    for (const QString& path : paths)
    {
        if (!existing.contains(path)) to_add.append(path);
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
    grouping_ = on ? grouping::album : saved_grouping_;
    update_row_layout();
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

void music_library_view::add_review_actions(QMenu& menu, QTreeWidgetItem* item)
{
    const auto keep = item->data(0, Qt::UserRole).toString();
    auto* analysis = manager_->analysis();
    menu.addAction("试听此版", this, [this, keep] { emit play_requested(keep); });
    auto* details = menu.addMenu("音质信息");
    const auto info = analysis->cache().value(keep);
    details->addAction(QString("响度 %1 LUFS · 范围 %2 LU").arg(info.loudness).arg(info.range))->setEnabled(false);
    details->addAction(QString("峰值 %1 dBFS · 高频 %2 dBFS").arg(info.peak).arg(info.high))->setEnabled(false);
    if (info.bitrate) details->addAction(QString("%1 kbps").arg(info.bitrate))->setEnabled(false);
    if (info.peak > 0) details->addAction("峰值超限")->setEnabled(false);
    if (info.errors) details->addAction("解码有提示，请检查首尾")->setEnabled(false);
    const auto* parent = item->parent();
    for (int i = 0; i < parent->childCount(); ++i)
    {
        if (parent->child(i) == item) continue;
        const auto remove = parent->child(i)->data(0, Qt::UserRole).toString();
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
