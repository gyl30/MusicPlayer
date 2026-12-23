#include <QApplication>
#include <QCloseEvent>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QScreen>
#include <QMessageBox>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QHeaderView>
#include <QMenu>
#include <QAction>
#include <QRandomGenerator>
#include <QFont>
#include <QCollator>
#include <QShortcut>
#include <QKeySequence>
#include <QTimer>
#include <QSettings>
#include <QLabel>
#include <QLineEdit>
#include <QStackedWidget>
#include <QButtonGroup>
#include <QPushButton>
#include <QMouseEvent>
#include <QWindow>
#include <QSize>
#include <QSet>
#include <QFontMetrics>
#include <QStyledItemDelegate>
#include <QPainter>
#include <QResizeEvent>
#include <QFileInfo>
#include <QDropEvent>
#include <QMimeData>
#include <QDirIterator>
#include <functional>

#include "log.h"
#include "themed_icon.h"
#include "tray_icon.h"
#include "quick_editor.h"
#include "playlist_window.h"
#include "playlist_manager.h"
#include "playback_controller.h"
#include "lyrics_widget.h"
#include "song_delegate.h"
#include "music_library_view.h"
#include "list_empty_hint.h"
#include "confirm_dialog.h"

class window_resize_handle final : public QWidget
{
public:
    window_resize_handle(QWidget* parent, Qt::Edges edges, Qt::CursorShape cursor) : QWidget(parent), edges_(edges)
    {
        setObjectName("windowResizeHandle");
        setCursor(cursor);
    }

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && window() != nullptr && window()->windowHandle() != nullptr
            && window()->windowHandle()->startSystemResize(edges_))
        {
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

private:
    Qt::Edges edges_;
};

class song_tree_widget final : public QTreeWidget
{
public:
    using QTreeWidget::QTreeWidget;
    std::function<void(const QPoint&)> songs_dropped;
    std::function<void(const QList<QUrl>&, const QPoint&)> files_dropped;

protected:
    // 展开箭头由 song_delegate 画在分组行内，点击箭头区域切换展开。
    void mousePressEvent(QMouseEvent* event) override
    {
        QTreeWidgetItem* item = itemAt(event->position().toPoint());
        if (event->button() == Qt::LeftButton && item != nullptr && item->childCount() > 0
            && event->position().x() < indentation() + kGroupArrowWidth)
        {
            item->setExpanded(!item->isExpanded());
            event->accept();
            return;
        }
        QTreeWidget::mousePressEvent(event);
    }

    // InternalMove 模式会拒绝外部拖入，从文件管理器拖入的文件需单独接受。
    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->source() == nullptr && event->mimeData()->hasUrls())
        {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
        QTreeWidget::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->source() == nullptr && event->mimeData()->hasUrls())
        {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
        QTreeWidget::dragMoveEvent(event);
    }

    // 歌单写入后由刷新重建节点。InternalMove 的拖动以 Move 结束时视图会自行删除源节点，
    // 因此落点处理后以 IgnoreAction 结束拖动。
    void dropEvent(QDropEvent* event) override
    {
        if (event->source() == nullptr && event->mimeData()->hasUrls())
        {
            files_dropped(event->mimeData()->urls(), event->position().toPoint());
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
        if (event->source() != this)
        {
            QTreeWidget::dropEvent(event);
            return;
        }
        songs_dropped(event->position().toPoint());
        event->setDropAction(Qt::IgnoreAction);
        event->accept();
        QDragLeaveEvent leave;
        QTreeWidget::dragLeaveEvent(&leave);
    }
};

static QTreeWidgetItem* find_item_by_id(QTreeWidget* tree, qint64 id)
{
    if (tree == nullptr || id == -1)
    {
        return nullptr;
    }
    for (int i = 0; i < tree->topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* item = tree->topLevelItem(i);
        if (item->data(0, Qt::UserRole).toLongLong() == id)
        {
            return item;
        }
    }
    return nullptr;
}

static void set_item_text_with_tooltip(QTreeWidgetItem* item, const QString& text)
{
    if (item == nullptr)
    {
        return;
    }

    const QString display_text = normalize_display_text(text);
    item->setText(0, display_text);
    item->setToolTip(0, display_text);
}

static void set_song_item_text_with_tooltip(QTreeWidgetItem* item, const QString& file_name)
{
    if (item == nullptr)
    {
        return;
    }

    const QString display_text = normalize_display_text(file_name);
    item->setText(0, display_text);
    item->setToolTip(0, file_name);
}

static void set_song_duration_text(QTreeWidgetItem* item, qint64 duration_ms)
{
    if (item == nullptr)
    {
        return;
    }

    const QString duration_text = format_duration_ms(duration_ms);
    item->setText(1, duration_text);
    item->setToolTip(1, duration_text);
    item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    item->setData(1, Qt::UserRole, duration_ms);
}

static void apply_playing_item_visual_state(QTreeWidgetItem* item)
{
    if (item != nullptr)
    {
        item->setData(0, kPlayingRole, true);
        item->treeWidget()->viewport()->update();  // 时长列也要重绘
    }
}

static void clear_playing_item_visual_state(QTreeWidgetItem* item)
{
    if (item != nullptr)
    {
        item->setData(0, kPlayingRole, QVariant());
        item->treeWidget()->viewport()->update();
    }
}

static QTreeWidgetItem* find_song_child_by_path(QTreeWidgetItem* playlist_item, const QString& file_path)
{
    if (playlist_item == nullptr || file_path.isEmpty())
    {
        return nullptr;
    }

    for (int i = 0; i < playlist_item->childCount(); ++i)
    {
        QTreeWidgetItem* song_item = playlist_item->child(i);
        if (song_item != nullptr && song_item->data(0, Qt::UserRole).toString() == file_path)
        {
            return song_item;
        }
    }

    return nullptr;
}

constexpr qint64 kPlaybackStateSaveIntervalMs = 10000;
constexpr qint64 kSeekStepMs = 5000;
constexpr int kLyricsPanelWidth = 360;
const QStringList kAudioFilePatterns{"*.mp3", "*.flac", "*.wav", "*.m4a", "*.ogg", "*.mp4", "*.webm"};

// 文件夹及其子文件夹中的音频文件，按路径自然顺序排列。
static QStringList audio_files_in_folder(const QString& folder)
{
    QStringList files;
    QDirIterator it(folder, kAudioFilePatterns, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
    {
        files.append(it.next());
    }
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(files.begin(), files.end(), collator);
    return files;
}

playlist_window::playlist_window(QWidget* parent) : QMainWindow(parent)
{
    setWindowFlags(Qt::FramelessWindowHint | Qt::Window);

    controller_ = new playback_controller(this);
    playlist_manager_ = new playlist_manager(this);
    player_window_ = new player_window(controller_, this);

    setup_ui();
    update_lyrics_button();
    setup_connections();

    playlist_manager_->initialize_and_load();
    populate_playlists_on_startup();
    restore_playback_state();
    apply_theme(QSettings("MusicPlayer", "MusicPlayer").value("appearance/dark", false).toBool());
    setWindowTitle("音乐播放器");
    centralWidget()->setMinimumWidth(340);
    layout()->setSizeConstraint(QLayout::SetNoConstraint);
    resize(540, 740);
    // 避免启动后焦点框落在第一个控制按钮上，按 Tab 再进入控件。
    centralWidget()->setFocus();
}

playlist_window::~playlist_window()
{
    save_playback_state();
    if (player_window_ != nullptr)
    {
        player_window_->close();
    }
}

void playlist_window::quit_application()
{
    hide();
    QApplication::quit();
}

void playlist_window::closeEvent(QCloseEvent* event)
{
    if (tray_icon_->isVisible())
    {
        hide();
        event->ignore();
        QSettings settings("MusicPlayer", "MusicPlayer");
        if (!settings.value("ui/tray_hint_shown", false).toBool())
        {
            tray_icon_->show_message("MusicPlayer 仍在运行", "窗口已隐藏到系统托盘，可从托盘图标重新打开或退出。");
            settings.setValue("ui/tray_hint_shown", true);
        }
    }
    else
    {
        event->accept();
    }
}

bool playlist_window::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == centralWidget() && event->type() == QEvent::Resize)
    {
        update_resize_handles();
    }
    if (lyrics_panel_ != nullptr && watched == lyrics_panel_->parentWidget() && event->type() == QEvent::Resize)
    {
        const QWidget* body = lyrics_panel_->parentWidget();
        lyrics_panel_->setGeometry(body->width() - kLyricsPanelWidth, 0, kLyricsPanelWidth, body->height());
    }
    if (watched != nullptr && watched->objectName() == QStringLiteral("appTitleBar") && event->type() == QEvent::MouseButtonPress)
    {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->button() == Qt::LeftButton && windowHandle() != nullptr)
        {
            windowHandle()->startSystemMove();
            return true;
        }
    }
    if (watched != nullptr && watched->objectName() == QStringLiteral("appTitleBar") && event->type() == QEvent::MouseButtonDblClick &&
        static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton)
    {
        isMaximized() ? showNormal() : showMaximized();
        return true;
    }

    return QMainWindow::eventFilter(watched, event);
}

void playlist_window::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    update_resize_handles();
    if (song_tree_widget_ != nullptr && (event->oldSize().width() < 480) != (event->size().width() < 480))
        song_tree_widget_->doItemsLayout();
}

void playlist_window::setup_ui()
{
    tray_icon_ = new tray_icon(this);
    tray_icon_->show();

    auto* central_widget = new QWidget(this);
    central_widget->setObjectName("appFrame");
    setCentralWidget(central_widget);
    central_widget->installEventFilter(this);

    auto* main_layout = new QVBoxLayout(central_widget);
    main_layout->setSizeConstraint(QLayout::SetNoConstraint);
    main_layout->setContentsMargins(1, 1, 1, 1);
    main_layout->setSpacing(0);

    auto* title_bar = new QWidget(central_widget);
    title_bar->setObjectName("appTitleBar");
    title_bar->setFixedHeight(40);
    title_bar->installEventFilter(this);

    auto* title_layout = new QHBoxLayout(title_bar);
    title_layout->setContentsMargins(12, 0, 6, 0);
    title_layout->setSpacing(3);

    auto* app_logo = new QLabel(title_bar);
    app_logo->setObjectName("appLogo");
    app_logo->setPixmap(themed_icon(":/icons/title-music.svg").pixmap(22, 22));
    app_logo->setFixedSize(24, 24);
    app_logo->setAttribute(Qt::WA_TransparentForMouseEvents);
    title_layout->addWidget(app_logo);
    auto* title_label = new QLabel("MusicPlayer", title_bar);
    title_label->setObjectName("appTitleText");
    title_label->setAttribute(Qt::WA_TransparentForMouseEvents);
    title_layout->addWidget(title_label);
    title_layout->addStretch();
    theme_button_ = new QPushButton(title_bar);
    theme_button_->setObjectName("themeButton");
    theme_button_->setFocusPolicy(Qt::NoFocus);
    title_layout->addWidget(theme_button_);
    connect(theme_button_, &QPushButton::clicked, this, [this]
    {
        apply_theme(!qApp->property("darkMode").toBool());
    });
    auto* minimize_button = new QPushButton(themed_icon(":/icons/minimize.svg"), "", title_bar);
    minimize_button->setObjectName("windowMinButton");
    minimize_button->setAccessibleName("最小化");
    minimize_button->setFocusPolicy(Qt::NoFocus);
    title_layout->addWidget(minimize_button);

    auto* maximize_button = new QPushButton(themed_icon(":/icons/maximize.svg"), "", title_bar);
    maximize_button->setObjectName("windowMaxButton");
    maximize_button->setAccessibleName("最大化或还原");
    maximize_button->setFocusPolicy(Qt::NoFocus);
    title_layout->addWidget(maximize_button);
    connect(maximize_button, &QPushButton::clicked, this, [this]
    {
        if (isMaximized()) showNormal();
        else showMaximized();
    });

    auto* close_button = new QPushButton(themed_icon(":/icons/close.svg"), "", title_bar);
    close_button->setObjectName("windowCloseButton");
    close_button->setAccessibleName("关闭");
    close_button->setFocusPolicy(Qt::NoFocus);
    title_layout->addWidget(close_button);

    main_layout->addWidget(title_bar);

    connect(minimize_button, &QPushButton::clicked, this, &playlist_window::showMinimized);
    connect(close_button, &QPushButton::clicked, this, &playlist_window::close);

    auto* song_tree = new song_tree_widget();
    song_tree->songs_dropped = [this](const QPoint& position) { handle_song_drop(position); };
    song_tree->files_dropped = [this](const QList<QUrl>& urls, const QPoint& position) { handle_file_drop(urls, position); };
    song_tree_widget_ = song_tree;
    song_tree_widget_->setObjectName("songTreeWidget");
    song_tree_widget_->setColumnCount(2);
    song_tree_widget_->setItemDelegate(new song_delegate(song_delegate::rows::nested_in_playlists, song_tree_widget_));
    song_tree_widget_->setUniformRowHeights(true);
    song_tree_widget_->setMouseTracking(true);
    song_tree_widget_->header()->hide();
    song_tree_widget_->header()->setStretchLastSection(false);
    song_tree_widget_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    song_tree_widget_->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    song_tree_widget_->setColumnWidth(1, 40);
    song_tree_widget_->setIndentation(6);
    song_tree_widget_->setContextMenuPolicy(Qt::CustomContextMenu);
    song_tree_widget_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    song_tree_widget_->setFrameShape(QFrame::NoFrame);
    song_tree_widget_->setTextElideMode(Qt::ElideRight);
    song_tree_widget_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    song_tree_widget_->setAlternatingRowColors(false);
    song_tree_widget_->setDragDropMode(QAbstractItemView::InternalMove);

    auto* body = new QWidget(central_widget);
    body->setObjectName("playerBody");
    auto* body_layout = new QHBoxLayout(body);
    body_layout->setContentsMargins(0, 0, 0, 0);
    body_layout->setSpacing(0);
    auto* playback_page = new QWidget(body);
    playback_page->setObjectName("playbackPage");
    playback_page->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    auto* playback_layout = new QBoxLayout(QBoxLayout::TopToBottom, playback_page);
    playback_layout->setContentsMargins(10, 8, 10, 10);
    playback_layout->setSpacing(10);
    auto* library_panel = new QWidget(playback_page);
    library_panel->setMinimumWidth(0);
    library_panel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* library = new QVBoxLayout(library_panel);
    library->setContentsMargins(0, 0, 0, 0);
    library->setSpacing(8);
    library->addWidget(player_window_);
    auto* library_layout = new QHBoxLayout();
    library_layout->setSpacing(6);
    // 音乐库管理所有导入的文件，播放列表组织播放顺序；两者在同一位置切换显示。
    auto* library_tab = new QPushButton("音乐库", library_panel);
    library_tab->setObjectName("libraryTabButton");
    auto* playlist_tab = new QPushButton("播放列表", library_panel);
    playlist_tab->setObjectName("playlistTabButton");
    auto* tab_group = new QButtonGroup(library_panel);
    for (auto* tab : {library_tab, playlist_tab})
    {
        tab->setCheckable(true);
        tab->setFocusPolicy(Qt::TabFocus);
        tab_group->addButton(tab);
        library_layout->addWidget(tab);
    }
    playlist_tab->setChecked(true);
    library_layout->addStretch();
    auto* search_button = new QPushButton(themed_icon(":/icons/search.svg"), "", playback_page);
    search_button->setObjectName("searchButton");
    search_button->setAccessibleName("搜索");
    search_button->setToolTip("搜索（Ctrl+F）");
    search_button->setFocusPolicy(Qt::TabFocus);
    connect(search_button, &QPushButton::clicked, this, [this] { search_edit_->isVisible() ? close_search() : open_search(); });
    library_layout->addWidget(search_button);
    auto* add_button = new QPushButton(themed_icon(":/icons/add.svg"), "", playback_page);
    add_button->setObjectName("addMusicButton");
    add_button->setAccessibleName("添加音乐");
    connect(add_button, &QPushButton::clicked, this, [this, add_button] { show_add_menu(add_button); });
    library_layout->addWidget(add_button);
    lyrics_button_ = new QPushButton(themed_icon(":/icons/lyrics-unavailable.svg"), "", playback_page);
    lyrics_button_->setObjectName("lyricsButton");
    lyrics_button_->setFocusPolicy(Qt::TabFocus);
    library_layout->addWidget(lyrics_button_);
    connect(lyrics_button_, &QPushButton::clicked, this, [this] { set_lyrics_open(!lyrics_open_); });

    library->addLayout(library_layout);
    search_edit_ = new QLineEdit(library_panel);
    search_edit_->setObjectName("songSearchEdit");
    search_edit_->setPlaceholderText("搜索歌曲（Esc 关闭）");
    search_edit_->setClearButtonEnabled(true);
    search_edit_->hide();
    library->addWidget(search_edit_);
    song_tree_widget_->setMinimumHeight(80);
    empty_hint_ = new list_empty_hint(song_tree_widget_);
    connect(empty_hint_, &list_empty_hint::action_clicked, this, &playlist_window::show_add_menu);
    list_stack_ = new QStackedWidget(library_panel);
    list_stack_->addWidget(song_tree_widget_);
    library_view_ = new music_library_view(playlist_manager_, list_stack_);
    list_stack_->addWidget(library_view_);
    library->addWidget(list_stack_, 1);
    connect(library_tab, &QPushButton::toggled, this, [this](bool checked)
    {
        list_stack_->setCurrentWidget(checked ? static_cast<QWidget*>(library_view_) : song_tree_widget_);
    });
    connect(library_view_, &music_library_view::play_requested, this, &playlist_window::play_library_song);
    connect(library_view_, &music_library_view::add_requested, this, &playlist_window::show_add_menu);
    playback_layout->addWidget(library_panel, 1);

    body_layout->addWidget(playback_page, 1);
    lyrics_panel_ = new QWidget(body);
    lyrics_panel_->setObjectName("lyricsPanel");
    auto* lyric_layout = new QVBoxLayout(lyrics_panel_);
    lyric_layout->setContentsMargins(12, 8, 12, 8);
    lyrics_view_ = new lyrics_widget(lyrics_panel_);
    lyrics_view_->setObjectName("lyricsView");
    connect(lyrics_view_, &lyrics_widget::line_clicked, this, [this](qint64 timestamp_ms)
    {
        if (controller_->is_media_loaded()) controller_->seek(timestamp_ms);
    });
    lyric_layout->addWidget(lyrics_view_, 1);
    // 歌词面板不参与主体布局：普通窗口时占据加宽出的右侧区域，最大化时浮在右侧。
    lyrics_panel_->hide();
    body->installEventFilter(this);

    main_layout->addWidget(body, 1);
    resize_handles_ = {
        new window_resize_handle(central_widget, Qt::TopEdge | Qt::LeftEdge, Qt::SizeFDiagCursor),
        new window_resize_handle(central_widget, Qt::TopEdge, Qt::SizeVerCursor),
        new window_resize_handle(central_widget, Qt::TopEdge | Qt::RightEdge, Qt::SizeBDiagCursor),
        new window_resize_handle(central_widget, Qt::LeftEdge, Qt::SizeHorCursor),
        new window_resize_handle(central_widget, Qt::RightEdge, Qt::SizeHorCursor),
        new window_resize_handle(central_widget, Qt::BottomEdge | Qt::LeftEdge, Qt::SizeBDiagCursor),
        new window_resize_handle(central_widget, Qt::BottomEdge, Qt::SizeVerCursor),
        new window_resize_handle(central_widget, Qt::BottomEdge | Qt::RightEdge, Qt::SizeFDiagCursor)
    };
    update_resize_handles();

    connect(tray_icon_,
            &tray_icon::show_hide_triggered,
            this,
            [this]()
            {
                if (isVisible())
                {
                    hide();
                }
                else
                {
                    show();
                }
            });
    connect(tray_icon_, &tray_icon::quit_triggered, this, &playlist_window::quit_application);
}

void playlist_window::apply_theme(bool dark)
{
    QFile style(dark ? ":/style/stylesheet-dark.qss" : ":/style/stylesheet.qss");
    if (!style.open(QIODevice::ReadOnly))
    {
        return;
    }

    qApp->setProperty("darkMode", dark);
    qApp->setStyleSheet(QString::fromUtf8(style.readAll()));
    theme_button_->setIcon(themed_icon(dark ? ":/icons/moon.svg" : ":/icons/sun.svg"));
    theme_button_->setToolTip(dark ? "切换到亮色模式" : "切换到暗色模式");
    theme_button_->setAccessibleName(theme_button_->toolTip());
    QSettings("MusicPlayer", "MusicPlayer").setValue("appearance/dark", dark);
}

void playlist_window::update_resize_handles()
{
    if (resize_handles_.size() != 8 || centralWidget() == nullptr)
    {
        return;
    }

    constexpr int border = 8;
    const int width = centralWidget()->width();
    const int height = centralWidget()->height();
    const int inner_width = qMax(0, width - border * 2);
    const int inner_height = qMax(0, height - border * 2);
    resize_handles_[0]->setGeometry(0, 0, border, border);
    resize_handles_[1]->setGeometry(border, 0, inner_width, border);
    resize_handles_[2]->setGeometry(width - border, 0, border, border);
    resize_handles_[3]->setGeometry(0, border, border, inner_height);
    resize_handles_[4]->setGeometry(width - border, border, border, inner_height);
    resize_handles_[5]->setGeometry(0, height - border, border, border);
    resize_handles_[6]->setGeometry(border, height - border, inner_width, border);
    resize_handles_[7]->setGeometry(width - border, height - border, border, border);
}

void playlist_window::update_lyrics_button()
{
    if (lyrics_button_ == nullptr || lyrics_view_ == nullptr) return;

    if (!lyrics_view_->has_lyrics())
    {
        lyrics_button_->setIcon(themed_icon(":/icons/lyrics-unavailable.svg"));
        lyrics_button_->setAccessibleName("无歌词");
        lyrics_button_->setToolTip(lyrics_open_ ? "当前歌曲没有歌词，点击隐藏歌词" : "当前歌曲没有歌词，点击显示歌词");
    }
    else if (lyrics_open_)
    {
        lyrics_button_->setIcon(themed_icon(":/icons/lyrics-active.svg"));
        lyrics_button_->setAccessibleName("隐藏歌词");
        lyrics_button_->setToolTip("隐藏歌词");
    }
    else
    {
        lyrics_button_->setIcon(themed_icon(":/icons/lyrics.svg"));
        lyrics_button_->setAccessibleName("显示歌词");
        lyrics_button_->setToolTip("显示歌词");
    }
}

void playlist_window::set_lyrics_open(bool open)
{
    if (lyrics_panel_ == nullptr || lyrics_open_ == open) return;
    lyrics_open_ = open;
    update_lyrics_button();
    lyrics_panel_->setVisible(open);
    if (open) lyrics_panel_->raise();
    update_lyrics_geometry();
}

void playlist_window::update_lyrics_geometry()
{
    // 最大化或全屏时窗口无法加宽，保持现有尺寸，歌词浮在右侧。
    const bool resizable = !isMaximized() && !isFullScreen();
    // 先调整预留宽度，窗口尺寸变化时布局即为最终状态，避免主界面闪动。
    const bool widen = resizable ? lyrics_open_ : lyrics_widened_window_;
    lyrics_panel_->parentWidget()->layout()->setContentsMargins(0, 0, resizable && widen ? kLyricsPanelWidth : 0, 0);
    lyrics_panel_->parentWidget()->layout()->activate();
    if (resizable && lyrics_open_ != lyrics_widened_window_)
    {
        QRect target = geometry();
        if (lyrics_open_)
        {
            target.setWidth(target.width() + kLyricsPanelWidth);
            const QRect available = screen()->availableGeometry();
            lyrics_window_shift_ = qBound(0, target.right() - available.right(), qMax(0, target.left() - available.left()));
            target.translate(-lyrics_window_shift_, 0);
        }
        else
        {
            target.setWidth(target.width() - kLyricsPanelWidth);
            target.translate(lyrics_window_shift_, 0);
            lyrics_window_shift_ = 0;
        }
        lyrics_widened_window_ = lyrics_open_;
        setGeometry(target);
    }
}

void playlist_window::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange && lyrics_panel_ != nullptr)
    {
        // 还原后窗口才有正常几何，此时再补做加宽或收回。
        QTimer::singleShot(0, this, &playlist_window::update_lyrics_geometry);
    }
}

void playlist_window::open_search()
{
    search_edit_->show();
    search_edit_->setFocus();
    search_edit_->selectAll();
}

void playlist_window::close_search()
{
    search_edit_->clear();
    search_edit_->hide();
    list_stack_->currentWidget()->setFocus();
}

void playlist_window::setup_connections()
{
    connect(song_tree_widget_, &QTreeWidget::itemDoubleClicked, this, &playlist_window::on_tree_item_double_clicked);

    connect(search_edit_, &QLineEdit::textChanged, this, &playlist_window::apply_song_filter);
    connect(search_edit_, &QLineEdit::textChanged, library_view_, &music_library_view::set_filter);
    connect(new QShortcut(QKeySequence::Find, this), &QShortcut::activated, this, &playlist_window::open_search);
    connect(new QShortcut(Qt::Key_Escape, search_edit_, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, &playlist_window::close_search);
    connect(search_edit_, &QLineEdit::returnPressed, this, [this]
    {
        if (library_page_active())
        {
            library_view_->focus_first_match();
            return;
        }
        for (int i = 0; i < song_tree_widget_->topLevelItemCount(); ++i)
        {
            QTreeWidgetItem* playlist_item = song_tree_widget_->topLevelItem(i);
            for (int j = 0; j < playlist_item->childCount(); ++j)
            {
                if (!playlist_item->child(j)->isHidden())
                {
                    song_tree_widget_->setCurrentItem(playlist_item->child(j));
                    song_tree_widget_->setFocus();
                    return;
                }
            }
        }
    });
    connect(new QShortcut(Qt::Key_Space, this), &QShortcut::activated, this, &playlist_window::toggle_playback);
    connect(new QShortcut(Qt::Key_Left, this), &QShortcut::activated, this, [this] { seek_relative(-kSeekStepMs); });
    connect(new QShortcut(Qt::Key_Right, this), &QShortcut::activated, this, [this] { seek_relative(kSeekStepMs); });
    connect(new QShortcut(Qt::CTRL | Qt::Key_Left, this), &QShortcut::activated, this, &playlist_window::on_previous_requested);
    connect(new QShortcut(Qt::CTRL | Qt::Key_Right, this), &QShortcut::activated, this, &playlist_window::on_next_requested);
    const auto activate_current_item = [this]
    {
        QTreeWidgetItem* item = song_tree_widget_->currentItem();
        if (item == nullptr)
        {
            return;
        }
        if (item->parent() == nullptr)
        {
            item->setExpanded(!item->isExpanded());
            return;
        }
        on_tree_item_double_clicked(item, 0);
    };
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter})
    {
        connect(new QShortcut(key, song_tree_widget_, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, activate_current_item);
    }
    connect(new QShortcut(QKeySequence::Delete, song_tree_widget_, nullptr, nullptr, Qt::WidgetShortcut),
            &QShortcut::activated,
            this,
            &playlist_window::on_remove_songs_action);
    connect(song_tree_widget_, &QTreeWidget::customContextMenuRequested, this, &playlist_window::on_song_tree_context_menu_requested);

    connect(playlist_manager_, &playlist_manager::playlist_added, this, &playlist_window::on_playlist_added);
    connect(playlist_manager_, &playlist_manager::playlist_removed, this, &playlist_window::on_playlist_removed);
    connect(playlist_manager_, &playlist_manager::playlist_renamed, this, &playlist_window::on_playlist_renamed);
    connect(playlist_manager_, &playlist_manager::songs_changed_in_playlist, this, &playlist_window::on_songs_changed);

    connect(playlist_manager_, &playlist_manager::songs_scanned, this, [this](const QMap<QString, qint64>& durations)
    {
        for (int i = 0; i < song_tree_widget_->topLevelItemCount(); ++i)
        {
            auto* playlist = song_tree_widget_->topLevelItem(i);
            for (int j = 0; j < playlist->childCount(); ++j)
            {
                auto* item = playlist->child(j);
                const auto duration = durations.constFind(item->data(0, Qt::UserRole).toString());
                if (duration != durations.constEnd())
                {
                    set_song_duration_text(item, duration.value());
                }
            }
        }
        update_duration_column_width(song_tree_widget_);
    });

    connect(controller_, &playback_controller::playback_started, this, &playlist_window::on_playback_started);
    connect(controller_, &playback_controller::playback_finished, this, &playlist_window::handle_playback_finished);
    connect(controller_, &playback_controller::playback_error, this, &playlist_window::handle_playback_error_strategy);
    connect(controller_, &playback_controller::file_unavailable, this, &playlist_window::on_file_unavailable);
    connect(controller_,
            &playback_controller::track_info_ready,
            this,
            [this](qint64 duration_ms) { current_duration_ms_ = qMax<qint64>(0, duration_ms); });
    connect(controller_,
            &playback_controller::progress_updated,
            this,
            [this](qint64 current_ms, qint64 total_ms)
            {
                if (current_ms > current_progress_ms_)
                {
                    consecutive_failures_ = 0;
                }
                current_progress_ms_ = current_ms;
                current_duration_ms_ = qMax<qint64>(0, total_ms);
                if (qAbs(current_ms - last_saved_progress_ms_) >= kPlaybackStateSaveIntervalMs)
                {
                    save_playback_state();
                }
                if (lyrics_view_ != nullptr)
                {
                    lyrics_view_->set_current_time(current_ms);
                }
            });
    connect(controller_, &playback_controller::playback_paused, this, &playlist_window::save_playback_state);
    connect(controller_,
            &playback_controller::seek_completed,
            this,
            [this](qint64 actual_ms)
            {
                current_progress_ms_ = qMax<qint64>(0, actual_ms);
                lyrics_view_->set_current_time(current_progress_ms_);
                save_playback_state();
            });
    connect(controller_,
            &playback_controller::lyrics_updated,
            this,
            [this](const QList<LyricLine>& lyrics)
            {
                if (lyrics_view_ == nullptr)
                {
                    return;
                }

                lyrics_view_->set_lyrics(lyrics);
                lyrics_view_->set_current_time(current_progress_ms_);
                update_lyrics_button();
            });

    connect(player_window_, &player_window::next_requested, this, &playlist_window::on_next_requested);
    connect(player_window_, &player_window::previous_requested, this, &playlist_window::on_previous_requested);
    connect(player_window_, &player_window::stop_requested, this, &playlist_window::on_stop_requested);
    connect(player_window_, &player_window::play_requested, this, &playlist_window::on_play_requested);
    connect(player_window_, &player_window::playback_mode_changed, this, &playlist_window::on_playback_mode_changed);
}

static const char* playback_mode_name(playback_mode mode)
{
    switch (mode)
    {
        case playback_mode::ListLoop:
            return "列表循环";
        case playback_mode::SingleLoop:
            return "单曲循环";
        case playback_mode::Shuffle:
            return "随机";
        case playback_mode::Sequential:
            return "顺序";
    }
    return "未知";
}

void playlist_window::on_playback_mode_changed(playback_mode new_mode)
{
    LOG_INFO("播放模式 mode {}", playback_mode_name(new_mode));
    current_mode_ = new_mode;
    if (!library_queue_.isEmpty())
    {
        build_library_queue(current_playing_file_path_);
        return;
    }
    if (current_mode_ == playback_mode::Shuffle && currently_playing_item_ != nullptr)
    {
        QTreeWidgetItem* playlist_item = currently_playing_item_->parent();
        if (playlist_item != nullptr)
        {
            int current_song_index = playlist_item->indexOfChild(currently_playing_item_);
            generate_shuffled_list(playlist_item, current_song_index);
            current_shuffle_index_ = 0;
        }
    }
    else if (current_mode_ != playback_mode::Shuffle)
    {
        shuffled_indices_.clear();
        current_shuffle_index_ = -1;
    }
}

void playlist_window::on_stop_requested()
{
    controller_->stop();
    clear_playing_indicator();
    restored_song_item_ = nullptr;
    current_playing_file_path_.clear();
    library_view_->set_playing_path({});
    library_queue_.clear();
    library_queue_index_ = -1;
    current_playing_playlist_id_ = -1;
    detached_index_ = -1;
    current_progress_ms_ = 0;
    current_duration_ms_ = 0;
    pending_restore_seek_ms_ = -1;
    shuffled_indices_.clear();
    current_shuffle_index_ = -1;
    player_window_->on_playback_stopped();
    if (lyrics_view_ != nullptr)
    {
        lyrics_view_->clear();
        update_lyrics_button();
    }
}

void playlist_window::toggle_playback()
{
    if (!controller_->is_media_loaded())
    {
        on_play_requested();
        return;
    }
    controller_->pause_resume();
}

void playlist_window::seek_relative(qint64 offset_ms)
{
    if (!controller_->is_media_loaded())
    {
        return;
    }
    qint64 target = qMax<qint64>(0, current_progress_ms_ + offset_ms);
    if (current_duration_ms_ > 0)
    {
        target = qMin(target, current_duration_ms_);
    }
    controller_->seek(target);
}

void playlist_window::on_play_requested()
{
    LOG_DEBUG("播放按钮 restored {} current {} progress_ms {} file {}",
             restored_song_item_ != nullptr,
             currently_playing_item_ != nullptr,
             current_progress_ms_,
             current_playing_file_path_.toStdString());
    if (restored_song_item_ != nullptr)
    {
        play_song_item(restored_song_item_, true, current_progress_ms_);
        return;
    }

    if (currently_playing_item_ != nullptr)
    {
        play_song_item(currently_playing_item_, true, current_progress_ms_);
        return;
    }

    if (!library_queue_.isEmpty())
    {
        play_library_entry(library_queue_index_, current_progress_ms_);
        return;
    }

    if (!play_first_song_in_list())
    {
        QMessageBox::information(this, "没有可播放歌曲", "请先添加歌曲。");
    }
}

void playlist_window::on_playback_started(const QString& file_path, const QString& file_name)
{
    (void)file_path;
    (void)file_name;

    if (pending_restore_seek_ms_ <= 0)
    {
        current_progress_ms_ = 0;
    }
    pending_restore_seek_ms_ = -1;

    clear_playing_indicator();
    library_view_->set_playing_path(current_playing_file_path_);
    if (lyrics_view_ != nullptr)
    {
        lyrics_view_->clear();
        update_lyrics_button();
    }

    if (clicked_song_item_ != nullptr && clicked_song_item_->data(0, Qt::UserRole).toString() == current_playing_file_path_)
    {
        currently_playing_item_ = clicked_song_item_;
        apply_playing_item_visual_state(currently_playing_item_);
        if (currently_playing_item_->parent() != nullptr)
        {
            current_playing_playlist_id_ = currently_playing_item_->parent()->data(0, Qt::UserRole).toLongLong();
            currently_playing_item_->parent()->setExpanded(true);
        }
        song_tree_widget_->clearSelection();
        song_tree_widget_->setCurrentItem(currently_playing_item_);
        currently_playing_item_->setSelected(true);
        song_tree_widget_->scrollToItem(currently_playing_item_, QAbstractItemView::EnsureVisible);
    }
    save_playback_state();
}

void playlist_window::on_file_unavailable(const QString& file_path)
{
    const QString message = QString("音乐文件不存在或无法访问：%1").arg(file_path);
    if (clicked_song_item_ != nullptr && clicked_song_item_->parent() != nullptr)
    {
        clear_playing_indicator();
        currently_playing_item_ = clicked_song_item_;
    }
    auto* warning = findChild<QMessageBox*>("missingFileWarning");
    if (warning == nullptr)
    {
        warning = new QMessageBox(QMessageBox::Warning, "音乐文件不可用", {}, QMessageBox::Ok, this);
        warning->setObjectName("missingFileWarning");
        warning->setAttribute(Qt::WA_DeleteOnClose);
        warning->setModal(false);
    }
    warning->setText(message);
    warning->show();
    warning->raise();
    handle_playback_error_strategy(message);
}

void playlist_window::handle_playback_error_strategy(const QString& error_message)
{
    LOG_WARN("播放出错 consecutive {} file {} error {}", consecutive_failures_ + 1, current_playing_file_path_.toStdString(), error_message.toStdString());
    consecutive_failures_++;

    if (consecutive_failures_ >= MAX_CONSECUTIVE_FAILURES)
    {
        LOG_ERROR("连续失败达到上限 停止播放 consecutive {}", MAX_CONSECUTIVE_FAILURES);
        on_stop_requested();

        QMessageBox::warning(
            this, "播放停止", QString("连续 %1 首歌曲播放失败，已停止播放。\n最后错误: %2").arg(MAX_CONSECUTIVE_FAILURES).arg(error_message));

        consecutive_failures_ = 0;
        return;
    }

    LOG_INFO("播放出错 自动跳到下一首");

    QTimer::singleShot(200, this, [this]() { this->on_next_requested(); });
}

void playlist_window::generate_shuffled_list(QTreeWidgetItem* playlist_item, int start_song_index)
{
    if (playlist_item == nullptr)
    {
        return;
    }
    shuffled_indices_.clear();
    const int song_count = playlist_item->childCount();
    if (song_count == 0)
    {
        return;
    }

    for (int i = 0; i < song_count; ++i)
    {
        shuffled_indices_.append(i);
    }

    std::shuffle(shuffled_indices_.begin(), shuffled_indices_.end(), *QRandomGenerator::global());

    if (start_song_index != -1)
    {
        const int current_pos = static_cast<int>(shuffled_indices_.indexOf(start_song_index));
        if (current_pos != -1)
        {
            shuffled_indices_.swapItemsAt(0, current_pos);
        }
    }
}

void playlist_window::restore_playback_state()
{
    QSettings settings("MusicPlayer", "MusicPlayer");

    const QString file_path = settings.value("playback/filePath").toString();
    const qint64 position_ms = qMax<qint64>(0, settings.value("playback/positionMs", 0).toLongLong());
    qint64 duration_ms = qMax<qint64>(0, settings.value("playback/durationMs", 0).toLongLong());
    const int saved_mode = settings.value("playback/mode", static_cast<int>(playback_mode::ListLoop)).toInt();
    LOG_DEBUG("读取播放状态 config {} file {} position_ms {} duration_ms {} mode {}",
             settings.fileName().toStdString(),
             file_path.toStdString(),
             position_ms,
             duration_ms,
             saved_mode);
    const int min_mode = static_cast<int>(playback_mode::ListLoop);
    const int max_mode = static_cast<int>(playback_mode::Sequential);
    if (saved_mode >= min_mode && saved_mode <= max_mode)
    {
        player_window_->set_playback_mode(static_cast<playback_mode>(saved_mode));
    }

    if (file_path.isEmpty())
    {
        return;
    }

    QTreeWidgetItem* song_item = find_song_item_by_path(file_path);
    if (song_item == nullptr)
    {
        const QList<LibrarySong> songs = playlist_manager_->get_library_songs();
        const auto entry = std::find_if(songs.cbegin(), songs.cend(), [&](const LibrarySong& song) { return song.song.file_path == file_path; });
        if (entry == songs.cend())
        {
            LOG_INFO("上次播放的歌曲已不在音乐库中 不恢复 file {}", file_path.toStdString());
            return;
        }
        current_playing_file_path_ = file_path;
        current_progress_ms_ = position_ms;
        current_duration_ms_ = duration_ms > 0 ? duration_ms : qMax<qint64>(0, entry->song.duration_ms);
        build_library_queue(file_path);
        library_view_->set_playing_path(file_path);
        player_window_->restore_idle_state(entry->song.file_name, position_ms, current_duration_ms_);
        LOG_INFO("恢复上次播放的音乐库歌曲 file {} position_ms {}", file_path.toStdString(), position_ms);
        return;
    }

    if (duration_ms <= 0)
    {
        duration_ms = qMax<qint64>(0, song_item->data(1, Qt::UserRole).toLongLong());
    }

    current_playing_file_path_ = file_path;
    current_progress_ms_ = position_ms;
    current_duration_ms_ = duration_ms;
    pending_restore_seek_ms_ = -1;
    restored_song_item_ = song_item;
    clicked_song_item_ = song_item;
    mark_restored_song_item(song_item);
    library_view_->set_playing_path(file_path);
    player_window_->restore_idle_state(song_item->text(0), position_ms, duration_ms);
    LOG_INFO("恢复上次播放 file {} position_ms {} duration_ms {}", file_path.toStdString(), position_ms, duration_ms);
}

void playlist_window::save_playback_state()
{
    last_saved_progress_ms_ = current_progress_ms_;
    QSettings settings("MusicPlayer", "MusicPlayer");
    settings.setValue("playback/mode", static_cast<int>(current_mode_));

    if (current_playing_file_path_.isEmpty())
    {
        settings.remove("playback/filePath");
        settings.remove("playback/positionMs");
        settings.remove("playback/durationMs");
        settings.sync();
        return;
    }

    settings.setValue("playback/filePath", current_playing_file_path_);
    settings.setValue("playback/positionMs", current_progress_ms_);
    settings.setValue("playback/durationMs", current_duration_ms_);
    settings.sync();
    LOG_DEBUG("保存播放状态 config {} file {} position_ms {} duration_ms {} mode {}",
             settings.fileName().toStdString(),
             current_playing_file_path_.toStdString(),
             current_progress_ms_,
             current_duration_ms_,
             static_cast<int>(current_mode_));
}

QTreeWidgetItem* playlist_window::find_song_item_by_path(const QString& file_path) const
{
    if (song_tree_widget_ == nullptr || file_path.isEmpty())
    {
        return nullptr;
    }

    for (int i = 0; i < song_tree_widget_->topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* playlist_item = song_tree_widget_->topLevelItem(i);
        if (playlist_item == nullptr)
        {
            continue;
        }

        for (int j = 0; j < playlist_item->childCount(); ++j)
        {
            QTreeWidgetItem* song_item = playlist_item->child(j);
            if (song_item != nullptr && song_item->data(0, Qt::UserRole).toString() == file_path)
            {
                return song_item;
            }
        }
    }

    return nullptr;
}

void playlist_window::mark_restored_song_item(QTreeWidgetItem* item)
{
    if (item == nullptr || item->parent() == nullptr || song_tree_widget_ == nullptr)
    {
        return;
    }

    clear_playing_indicator();
    currently_playing_item_ = item;
    current_playing_playlist_id_ = item->parent()->data(0, Qt::UserRole).toLongLong();
    apply_playing_item_visual_state(currently_playing_item_);
    currently_playing_item_->parent()->setExpanded(true);
    song_tree_widget_->clearSelection();
    song_tree_widget_->setCurrentItem(currently_playing_item_);
    currently_playing_item_->setSelected(true);
    song_tree_widget_->scrollToItem(currently_playing_item_, QAbstractItemView::EnsureVisible);
}

void playlist_window::play_song_item(QTreeWidgetItem* item, bool increment_play_count, qint64 restore_position_ms)
{
    if (item == nullptr || item->parent() == nullptr)
    {
        return;
    }

    current_playing_file_path_ = item->data(0, Qt::UserRole).toString();
    current_playing_playlist_id_ = item->parent()->data(0, Qt::UserRole).toLongLong();
    library_queue_.clear();
    library_queue_index_ = -1;
    detached_index_ = -1;
    clicked_song_item_ = item;
    restored_song_item_ = nullptr;
    current_progress_ms_ = restore_position_ms > 0 ? restore_position_ms : 0;
    pending_restore_seek_ms_ = restore_position_ms > 0 ? restore_position_ms : -1;

    if (increment_play_count)
    {
        playlist_manager_->increment_play_count(current_playing_file_path_);
    }

    const qint64 start_position_ms = restore_position_ms > 0 ? restore_position_ms : 0;
    LOG_DEBUG("选中歌曲 playlist {} index {} file {} start_ms {}",
              current_playing_playlist_id_,
              item->parent()->indexOfChild(item),
              current_playing_file_path_.toStdString(),
              start_position_ms);
    controller_->play_file(current_playing_file_path_, start_position_ms);
}

void playlist_window::populate_playlists_on_startup()
{
    song_tree_widget_->blockSignals(true);
    song_tree_widget_->clear();
    for (const auto& summary : playlist_manager_->get_all_playlists())
    {
        const Playlist playlist = playlist_manager_->get_playlist_by_id(summary.id);
        auto* playlist_item = new QTreeWidgetItem(song_tree_widget_);
        set_item_text_with_tooltip(playlist_item, QString("%1 [%2]").arg(playlist.name).arg(playlist.songs.count()));
        playlist_item->setData(0, Qt::UserRole, playlist.id);
        playlist_item->setExpanded(false);

        for (const auto& song : playlist.songs)
        {
            auto* song_item = new QTreeWidgetItem(playlist_item);
            set_song_item_text_with_tooltip(song_item, song.file_name);
            set_song_duration_text(song_item, song.duration_ms);
            song_item->setData(0, Qt::UserRole, song.file_path);
        }
    }
    song_tree_widget_->blockSignals(false);
    update_duration_column_width(song_tree_widget_);
    update_empty_hint();
}

void playlist_window::on_playlist_added(const Playlist& new_playlist)
{
    song_tree_widget_->blockSignals(true);
    auto* playlist_item = new QTreeWidgetItem(song_tree_widget_);
    set_item_text_with_tooltip(playlist_item, QString("%1 [0]").arg(new_playlist.name));
    playlist_item->setData(0, Qt::UserRole, new_playlist.id);
    playlist_item->setExpanded(false);
    song_tree_widget_->blockSignals(false);
    apply_song_filter();
}

void playlist_window::on_playlist_removed(qint64 playlist_id)
{
    QTreeWidgetItem* item = find_item_by_id(song_tree_widget_, playlist_id);
    if (item == nullptr)
    {
        return;
    }
    if (playlist_id == current_playing_playlist_id_)
    {
        on_stop_requested();
    }
    if (clicked_song_item_ != nullptr && clicked_song_item_->parent() == item)
    {
        clicked_song_item_ = nullptr;
    }
    if (context_menu_item_ == item || (context_menu_item_ != nullptr && context_menu_item_->parent() == item))
    {
        context_menu_item_ = nullptr;
    }
    delete item;
    update_duration_column_width(song_tree_widget_);
    update_empty_hint();
}

void playlist_window::on_playlist_renamed(qint64 playlist_id) { on_songs_changed(playlist_id); }

void playlist_window::on_songs_changed(qint64 playlist_id)
{
    QTreeWidgetItem* item = find_item_by_id(song_tree_widget_, playlist_id);
    if (item == nullptr)
    {
        return;
    }

    const bool refreshed_restored_item = restored_song_item_ != nullptr && restored_song_item_->parent() == item &&
                                         restored_song_item_->data(0, Qt::UserRole).toString() == current_playing_file_path_;
    const int playing_index = currently_playing_item_ != nullptr && currently_playing_item_->parent() == item
                                  ? item->indexOfChild(currently_playing_item_)
                                  : -1;
    const Playlist playlist = playlist_manager_->get_playlist_by_id(playlist_id);
    if (playing_index >= 0)
    {
        currently_playing_item_ = nullptr;
    }
    if (clicked_song_item_ != nullptr && clicked_song_item_->parent() == item)
    {
        clicked_song_item_ = nullptr;
    }
    if (restored_song_item_ != nullptr && restored_song_item_->parent() == item)
    {
        restored_song_item_ = nullptr;
    }
    if (context_menu_item_ != nullptr && context_menu_item_->parent() == item)
    {
        context_menu_item_ = nullptr;
    }
    qDeleteAll(item->takeChildren());
    for (const auto& song : playlist.songs)
    {
        auto* song_item = new QTreeWidgetItem(item);
        set_song_item_text_with_tooltip(song_item, song.file_name);
        set_song_duration_text(song_item, song.duration_ms);
        song_item->setData(0, Qt::UserRole, song.file_path);
    }
    set_item_text_with_tooltip(item, QString("%1 [%2]").arg(playlist.name).arg(playlist.songs.count()));
    update_duration_column_width(song_tree_widget_);
    apply_song_filter();

    const bool detached = currently_playing_item_ == nullptr && detached_index_ >= 0;
    if (current_playing_file_path_.isEmpty() || (playing_index < 0 && !detached))
    {
        return;
    }

    QTreeWidgetItem* current_item = find_song_child_by_path(item, current_playing_file_path_);
    if (current_item == nullptr && playing_index >= 0)
    {
        // 跨歌单移动时，目标歌单可能已先完成刷新。
        current_item = find_song_item_by_path(current_playing_file_path_);
    }
    if (current_item != nullptr)
    {
        if (refreshed_restored_item)
        {
            restored_song_item_ = current_item;
        }
        attach_playing_item(current_item);
        return;
    }
    if (playing_index < 0)
    {
        return;
    }
    if (refreshed_restored_item)
    {
        // 只是上次退出时恢复的歌曲，没有正在进行的播放可以保留。
        on_stop_requested();
        return;
    }
    detached_index_ = playing_index;
}

void playlist_window::apply_song_filter()
{
    const QString keyword = search_edit_->text().trimmed();
    for (int i = 0; i < song_tree_widget_->topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* playlist_item = song_tree_widget_->topLevelItem(i);
        const qint64 id = playlist_item->data(0, Qt::UserRole).toLongLong();
        if (keyword.isEmpty())
        {
            playlist_item->setHidden(false);
            for (int j = 0; j < playlist_item->childCount(); ++j)
            {
                playlist_item->child(j)->setHidden(false);
            }
            if (expansion_before_filter_.contains(id))
            {
                playlist_item->setExpanded(expansion_before_filter_.value(id));
            }
            continue;
        }
        if (!expansion_before_filter_.contains(id))
        {
            expansion_before_filter_.insert(id, playlist_item->isExpanded());
        }
        int matches = 0;
        for (int j = 0; j < playlist_item->childCount(); ++j)
        {
            QTreeWidgetItem* song_item = playlist_item->child(j);
            const bool match = song_item->text(0).contains(keyword, Qt::CaseInsensitive);
            song_item->setHidden(!match);
            matches += match ? 1 : 0;
        }
        playlist_item->setHidden(matches == 0);
        playlist_item->setExpanded(matches > 0);
    }
    if (keyword.isEmpty())
    {
        expansion_before_filter_.clear();
    }
    update_empty_hint();
}

void playlist_window::update_empty_hint()
{
    const QString keyword = search_edit_->text().trimmed();
    bool any_song = false;
    bool any_visible = false;
    for (int i = 0; i < song_tree_widget_->topLevelItemCount(); ++i)
    {
        const QTreeWidgetItem* playlist_item = song_tree_widget_->topLevelItem(i);
        any_song = any_song || playlist_item->childCount() > 0;
        any_visible = any_visible || !playlist_item->isHidden();
    }
    if (song_tree_widget_->topLevelItemCount() == 0) empty_hint_->show_message("还没有播放列表", "新建播放列表");
    else if (!any_song) empty_hint_->show_message("播放列表还是空的，添加或拖入音乐后会显示在这里", "添加音乐");
    else if (!keyword.isEmpty() && !any_visible) empty_hint_->show_no_match(keyword);
    else empty_hint_->hide();
}

void playlist_window::attach_playing_item(QTreeWidgetItem* item)
{
    QTreeWidgetItem* playlist_item = item->parent();
    clicked_song_item_ = item;
    currently_playing_item_ = item;
    current_playing_playlist_id_ = playlist_item->data(0, Qt::UserRole).toLongLong();
    detached_index_ = -1;
    apply_playing_item_visual_state(item);
    if (current_mode_ == playback_mode::Shuffle)
    {
        generate_shuffled_list(playlist_item, playlist_item->indexOfChild(item));
        current_shuffle_index_ = 0;
    }
}

QTreeWidgetItem* playlist_window::detached_neighbor(int step) const
{
    QTreeWidgetItem* playlist_item = find_item_by_id(song_tree_widget_, current_playing_playlist_id_);
    if (playlist_item == nullptr || playlist_item->childCount() == 0)
    {
        return nullptr;
    }
    // 被移除歌曲的原位置现在由它后面的歌曲占据。
    const int index = step > 0 ? detached_index_ : detached_index_ - 1;
    if (index >= 0 && index < playlist_item->childCount())
    {
        return playlist_item->child(index);
    }
    if (current_mode_ == playback_mode::ListLoop || current_mode_ == playback_mode::Shuffle)
    {
        return playlist_item->child(step > 0 ? 0 : playlist_item->childCount() - 1);
    }
    return nullptr;
}

void playlist_window::on_song_tree_context_menu_requested(const QPoint& pos)
{
    context_menu_item_ = song_tree_widget_->itemAt(pos);

    QMenu context_menu(this);

    if (context_menu_item_ == nullptr)
    {
        auto* new_playlist_action = context_menu.addAction("新建播放列表");
        auto* cleanup_action = context_menu.addAction("清理失效文件");
        connect(new_playlist_action, &QAction::triggered, this, &playlist_window::on_create_playlist_action);
        connect(cleanup_action, &QAction::triggered, this, &playlist_window::on_cleanup_invalid_action);
    }
    else if (context_menu_item_->parent() == nullptr)
    {
        auto* add_songs_action = context_menu.addAction("添加歌曲");
        auto* add_folder_action = context_menu.addAction("添加文件夹");
        auto* sort_playlist_action = context_menu.addAction("排序列表");
        context_menu.addSeparator();
        auto* rename_action = context_menu.addAction("重命名");
        auto* delete_action = context_menu.addAction("删除播放列表");
        context_menu.addSeparator();
        auto* new_playlist_action = context_menu.addAction("新建播放列表");
        auto* cleanup_action = context_menu.addAction("清理失效文件");

        connect(add_songs_action, &QAction::triggered, this, &playlist_window::on_add_songs_action);
        connect(add_folder_action, &QAction::triggered, this, &playlist_window::on_add_folder_action);
        connect(sort_playlist_action, &QAction::triggered, this, &playlist_window::on_sort_playlist_action);
        connect(rename_action, &QAction::triggered, this, &playlist_window::on_rename_playlist_action);
        connect(delete_action, &QAction::triggered, this, &playlist_window::on_delete_playlist_action);
        connect(new_playlist_action, &QAction::triggered, this, &playlist_window::on_create_playlist_action);
        connect(cleanup_action, &QAction::triggered, this, &playlist_window::on_cleanup_invalid_action);
    }
    else
    {
        if (!context_menu_item_->isSelected())
        {
            song_tree_widget_->clearSelection();
            context_menu_item_->setSelected(true);
        }
        QMenu* copy_menu = context_menu.addMenu("添加到歌单");
        QMenu* move_menu = context_menu.addMenu("移动到歌单");
        const qint64 source_id = context_menu_item_->parent()->data(0, Qt::UserRole).toLongLong();
        for (const auto& playlist : playlist_manager_->get_all_playlists())
        {
            if (playlist.id == source_id)
            {
                continue;
            }
            const qint64 target_id = playlist.id;
            connect(copy_menu->addAction(playlist.name), &QAction::triggered, this,
                    [this, target_id] { on_copy_songs_action(target_id); });
            connect(move_menu->addAction(playlist.name), &QAction::triggered, this,
                    [this, target_id] { on_move_songs_action(target_id); });
        }
        copy_menu->setEnabled(!copy_menu->isEmpty());
        move_menu->setEnabled(!move_menu->isEmpty());
        context_menu.addSeparator();
        auto* remove_songs_action = context_menu.addAction("从播放列表移除");
        connect(remove_songs_action, &QAction::triggered, this, &playlist_window::on_remove_songs_action);
    }

    context_menu.exec(song_tree_widget_->viewport()->mapToGlobal(pos));
}

void playlist_window::on_create_playlist_action()
{
    is_creating_playlist_ = true;

    auto* editor = new quick_editor("新建播放列表", this);
    connect(editor, &quick_editor::editing_finished, this, &playlist_window::on_editing_finished);

    const QPoint pos = song_tree_widget_->viewport()->mapToGlobal(song_tree_widget_->rect().center());
    editor->move(pos.x() - (editor->width() / 2), pos.y() - (editor->height() / 2));
    editor->show();
}

void playlist_window::on_rename_playlist_action()
{
    if (context_menu_item_ == nullptr)
    {
        return;
    }
    is_creating_playlist_ = false;

    const qint64 playlist_id = context_menu_item_->data(0, Qt::UserRole).toLongLong();
    const Playlist playlist = playlist_manager_->get_playlist_by_id(playlist_id);

    auto* editor = new quick_editor(playlist.name, this);
    connect(editor, &quick_editor::editing_finished, this, &playlist_window::on_editing_finished);

    const QRect item_rect = song_tree_widget_->visualItemRect(context_menu_item_);
    const QPoint pos = song_tree_widget_->viewport()->mapToGlobal(item_rect.topLeft());
    editor->move(pos);
    editor->show();
}

void playlist_window::on_editing_finished(bool accepted, const QString& text)
{
    if (!accepted)
    {
        return;
    }

    const QString new_name = text.trimmed();
    if (new_name.isEmpty())
    {
        QMessageBox::warning(this, "无效名称", "播放列表名称不能为空");
        return;
    }

    if (is_creating_playlist_)
    {
        if (!playlist_manager_->create_new_playlist(new_name))
        {
            QMessageBox::warning(this, "保存失败", "无法创建歌单，请检查磁盘空间和文件访问权限后重试。");
        }
    }
    else
    {
        if (context_menu_item_ != nullptr)
        {
            const qint64 playlist_id = context_menu_item_->data(0, Qt::UserRole).toLongLong();
            if (!playlist_manager_->rename_playlist(playlist_id, new_name))
            {
                QMessageBox::warning(this, "保存失败", "歌单修改未能保存，请检查磁盘空间和文件访问权限后重试。");
                return;
            }
        }
    }
}

void playlist_window::on_delete_playlist_action()
{
    if (context_menu_item_ == nullptr)
    {
        return;
    }
    const qint64 playlist_id = context_menu_item_->data(0, Qt::UserRole).toLongLong();
    const QString playlist_name = playlist_manager_->get_playlist_by_id(playlist_id).name;

    if (confirm_action(this, "删除播放列表", QString("确定要删除播放列表“%1”吗？此操作无法撤销，音乐文件不会被删除。").arg(playlist_name), "删除"))
    {
        if (!playlist_manager_->delete_playlist(playlist_id))
        {
            QMessageBox::warning(this, "保存失败", "歌单修改未能保存，请检查磁盘空间和文件访问权限后重试。");
            return;
        }
    }
}

void playlist_window::show_add_menu(QPushButton* add_button)
{
    const QList<std::pair<import_source, QString>> sources{{import_source::files, "添加文件…"}, {import_source::folder, "添加文件夹…"}};
    QTreeWidgetItem* current = nullptr;
    if (!library_page_active())
    {
        current = song_tree_widget_->currentItem() != nullptr ? song_tree_widget_->currentItem() : song_tree_widget_->topLevelItem(0);
        if (current == nullptr)
        {
            on_create_playlist_action();
            return;
        }
        if (current->parent() != nullptr) current = current->parent();
    }

    // 每个菜单项记录导入来源和目标歌单在列表中的位置；音乐库页没有目标歌单。
    QMenu menu(this);
    for (const auto& [source, label] : sources)
    {
        if (current == nullptr || song_tree_widget_->topLevelItemCount() == 1)
        {
            menu.addAction(label)->setData(QVariantList{static_cast<int>(source), current != nullptr ? 0 : -1});
            continue;
        }
        // 有多个歌单时在子菜单中选择添加到哪个歌单，勾选标记当前歌单。
        QMenu* targets = menu.addMenu(label);
        for (int i = 0; i < song_tree_widget_->topLevelItemCount(); ++i)
        {
            QTreeWidgetItem* playlist_item = song_tree_widget_->topLevelItem(i);
            QAction* action = targets->addAction(playlist_manager_->get_playlist_by_id(playlist_item->data(0, Qt::UserRole).toLongLong()).name);
            action->setData(QVariantList{static_cast<int>(source), i});
            action->setCheckable(true);
            action->setChecked(playlist_item == current);
        }
    }
    QAction* chosen = menu.exec(add_button->mapToGlobal(QPoint(add_button->width() - menu.sizeHint().width(), add_button->height())));
    if (chosen == nullptr)
    {
        return;
    }
    const QVariantList choice = chosen->data().toList();
    const auto source = static_cast<import_source>(choice.value(0).toInt());
    const int target_index = choice.value(1).toInt();
    if (target_index < 0)
    {
        import_to_library(source);
        return;
    }
    context_menu_item_ = song_tree_widget_->topLevelItem(target_index);
    if (context_menu_item_ == nullptr)
    {
        return;
    }
    if (source == import_source::files)
    {
        on_add_songs_action();
    }
    else
    {
        on_add_folder_action();
    }
}

void playlist_window::on_add_songs_action()
{
    if (context_menu_item_ == nullptr || context_menu_item_->parent() != nullptr)
    {
        return;
    }
    const qint64 playlist_id = context_menu_item_->data(0, Qt::UserRole).toLongLong();

    const QStringList files =
        QFileDialog::getOpenFileNames(this, "选择要添加的音乐文件", "", QString("音频文件 (%1)").arg(kAudioFilePatterns.join(' ')));
    add_files_to_playlist(playlist_id, files);
}

bool playlist_window::library_page_active() const { return list_stack_->currentWidget() == library_view_; }

void playlist_window::on_add_folder_action()
{
    if (context_menu_item_ == nullptr || context_menu_item_->parent() != nullptr)
    {
        return;
    }
    const qint64 playlist_id = context_menu_item_->data(0, Qt::UserRole).toLongLong();
    add_files_to_playlist(playlist_id, choose_folder_audio_files());
}

QStringList playlist_window::choose_folder_audio_files()
{
    const QString folder = QFileDialog::getExistingDirectory(this, "选择要添加的文件夹");
    if (folder.isEmpty())
    {
        return {};
    }
    const QStringList files = audio_files_in_folder(folder);
    if (files.isEmpty())
    {
        QMessageBox::information(this, "没有可添加的音乐", "所选文件夹中没有支持的音频文件。");
    }
    return files;
}

void playlist_window::import_to_library(import_source source)
{
    const QStringList files = source == import_source::files
        ? QFileDialog::getOpenFileNames(this, "选择要导入音乐库的文件", "", QString("音频文件 (%1)").arg(kAudioFilePatterns.join(' ')))
        : choose_folder_audio_files();
    if (!files.isEmpty() && !playlist_manager_->add_songs_to_library(files))
    {
        QMessageBox::warning(this, "保存失败", "音乐库修改未能保存，请检查磁盘空间和文件访问权限后重试。");
    }
}

void playlist_window::play_library_song(const QString& file_path)
{
    // 已加入歌单的歌曲在包含它的第一个歌单中播放，其余按音乐库顺序播放。
    if (QTreeWidgetItem* item = find_song_item_by_path(file_path))
    {
        on_tree_item_double_clicked(item, 0);
        return;
    }
    build_library_queue(file_path);
    play_library_entry(library_queue_index_);
}

void playlist_window::build_library_queue(const QString& file_path)
{
    library_queue_ = library_view_->song_paths();
    if (current_mode_ == playback_mode::Shuffle)
    {
        std::shuffle(library_queue_.begin(), library_queue_.end(), *QRandomGenerator::global());
        library_queue_.removeOne(file_path);
        library_queue_.prepend(file_path);
    }
    else if (!library_queue_.contains(file_path))
    {
        // 正在播放的歌曲已从音乐库删除，下一首从头开始。
        library_queue_.prepend(file_path);
    }
    library_queue_index_ = static_cast<int>(library_queue_.indexOf(file_path));
}

void playlist_window::play_library_entry(int index, qint64 restore_position_ms)
{
    clear_playing_indicator();
    library_queue_index_ = index;
    current_playing_file_path_ = library_queue_.at(index);
    current_playing_playlist_id_ = -1;
    detached_index_ = -1;
    clicked_song_item_ = nullptr;
    restored_song_item_ = nullptr;
    current_progress_ms_ = restore_position_ms;
    pending_restore_seek_ms_ = restore_position_ms > 0 ? restore_position_ms : -1;
    playlist_manager_->increment_play_count(current_playing_file_path_);
    LOG_DEBUG("播放音乐库歌曲 index {} file {} start_ms {}", index, current_playing_file_path_.toStdString(), restore_position_ms);
    controller_->play_file(current_playing_file_path_, restore_position_ms);
}

bool playlist_window::step_library_queue(int step)
{
    const QStringList songs = library_view_->song_paths();
    const QSet<QString> available(songs.cbegin(), songs.cend());
    const int count = static_cast<int>(library_queue_.size());
    int index = library_queue_index_;
    for (int tried = 0; tried < count; ++tried)
    {
        index += step;
        if (index < 0 || index >= count)
        {
            if (current_mode_ != playback_mode::ListLoop && current_mode_ != playback_mode::Shuffle) return false;
            if (current_mode_ == playback_mode::Shuffle && step > 0)
            {
                // 新一轮不以刚播完的歌曲开头。
                std::shuffle(library_queue_.begin(), library_queue_.end(), *QRandomGenerator::global());
                if (library_queue_.first() == current_playing_file_path_) library_queue_.swapItemsAt(0, count - 1);
            }
            index = index < 0 ? count - 1 : 0;
        }
        // 建立队列后从音乐库删除的歌曲不再播放。
        if (available.contains(library_queue_.at(index)))
        {
            play_library_entry(index);
            return true;
        }
    }
    return false;
}

void playlist_window::add_files_to_playlist(qint64 playlist_id, const QStringList& files)
{
    if (!files.isEmpty())
    {
        const Playlist playlist = playlist_manager_->get_playlist_by_id(playlist_id);
        QSet<QString> known_paths;
        for (const auto& song : playlist.songs)
        {
            known_paths.insert(song.file_path);
        }

        QStringList files_to_add;
        int duplicate_count = 0;
        for (const QString& file : files)
        {
            if (known_paths.contains(file))
            {
                duplicate_count++;
                continue;
            }

            known_paths.insert(file);
            files_to_add.append(file);
        }

        if (files_to_add.isEmpty())
        {
            QMessageBox::information(this, "重复歌曲", "选择的歌曲已存在于当前播放列表。");
            return;
        }

        if (!playlist_manager_->add_songs_to_playlist(playlist_id, files_to_add))
        {
            QMessageBox::warning(this, "保存失败", "歌单修改未能保存，请检查磁盘空间和文件访问权限后重试。");
            return;
        }

        if (duplicate_count > 0)
        {
            QMessageBox::information(this, "已跳过重复歌曲", QString("已添加 %1 首歌曲，跳过 %2 首已存在的歌曲。").arg(files_to_add.count()).arg(duplicate_count));
        }
    }
}

QList<int> playlist_window::selected_song_indices(QTreeWidgetItem*& playlist_item) const
{
    // 多选跨越歌单时，只处理第一个选中歌曲所在的歌单。
    playlist_item = nullptr;
    QList<int> indices;
    for (QTreeWidgetItem* item : song_tree_widget_->selectedItems())
    {
        if (item->parent() == nullptr)
        {
            continue;
        }
        if (playlist_item == nullptr)
        {
            playlist_item = item->parent();
        }
        if (item->parent() == playlist_item)
        {
            indices.append(playlist_item->indexOfChild(item));
        }
    }
    std::sort(indices.begin(), indices.end());
    return indices;
}

void playlist_window::on_remove_songs_action()
{
    QTreeWidgetItem* playlist_item = nullptr;
    const QList<int> indices_to_remove = selected_song_indices(playlist_item);
    if (indices_to_remove.isEmpty())
    {
        return;
    }

    const qint64 playlist_id = playlist_item->data(0, Qt::UserRole).toLongLong();
    if (!playlist_manager_->remove_songs_from_playlist(playlist_id, indices_to_remove))
    {
        QMessageBox::warning(this, "保存失败", "歌单修改未能保存，请检查磁盘空间和文件访问权限后重试。");
    }
}

void playlist_window::on_copy_songs_action(qint64 target_id) { transfer_selected_songs(target_id, song_transfer::copy); }

void playlist_window::on_move_songs_action(qint64 target_id) { transfer_selected_songs(target_id, song_transfer::move); }

void playlist_window::transfer_selected_songs(qint64 target_id, song_transfer transfer, int position)
{
    QTreeWidgetItem* source_item = nullptr;
    const QList<int> indices = selected_song_indices(source_item);
    if (indices.isEmpty())
    {
        return;
    }
    const qint64 source_id = source_item->data(0, Qt::UserRole).toLongLong();
    const bool reorder = source_id == target_id;
    if (reorder && transfer == song_transfer::copy)
    {
        return;
    }
    Playlist source = playlist_manager_->get_playlist_by_id(source_id);
    Playlist target = reorder ? Playlist{} : playlist_manager_->get_playlist_by_id(target_id);
    if (source.id == -1 || (!reorder && target.id == -1) || indices.last() >= source.songs.size())
    {
        return;
    }

    QList<Song> selected;
    for (int index : indices)
    {
        selected.append(source.songs.at(index));
    }
    if (transfer == song_transfer::move)
    {
        for (auto it = indices.crbegin(); it != indices.crend(); ++it)
        {
            source.songs.removeAt(*it);
        }
    }

    QList<Song>& destination = reorder ? source.songs : target.songs;
    int insert_at = position < 0 ? static_cast<int>(destination.size()) : position;
    if (reorder)
    {
        // 插入位置按移除前的行号给出，需扣除其前方被移走的歌曲。
        insert_at -= static_cast<int>(std::count_if(indices.cbegin(), indices.cend(), [position](int index) { return index < position; }));
    }
    insert_at = qBound(0, insert_at, static_cast<int>(destination.size()));
    QSet<QString> existing_paths;
    for (const auto& song : destination)
    {
        existing_paths.insert(song.file_path);
    }
    for (const auto& song : selected)
    {
        if (!existing_paths.contains(song.file_path))
        {
            existing_paths.insert(song.file_path);
            destination.insert(insert_at++, song);
        }
    }

    QMap<qint64, Playlist> changes{{source_id, source}};
    if (!reorder)
    {
        changes.insert(target_id, target);
        if (transfer == song_transfer::copy)
        {
            changes.remove(source_id);
        }
    }
    if (!playlist_manager_->save_playlists(changes))
    {
        QMessageBox::warning(this, "保存失败", "歌单修改未能保存，请检查磁盘空间和文件访问权限后重试。");
        return;
    }

    QTreeWidgetItem* target_item = find_item_by_id(song_tree_widget_, target_id);
    if (target_item == nullptr)
    {
        return;
    }
    song_tree_widget_->clearSelection();
    for (const auto& song : selected)
    {
        if (QTreeWidgetItem* item = find_song_child_by_path(target_item, song.file_path))
        {
            item->setSelected(true);
        }
    }
}

void playlist_window::handle_song_drop(const QPoint& position)
{
    QTreeWidgetItem* target = song_tree_widget_->itemAt(position);
    if (target == nullptr)
    {
        return;
    }
    QTreeWidgetItem* playlist_item = target->parent() != nullptr ? target->parent() : target;
    int insert_at = -1;
    if (target->parent() != nullptr)
    {
        insert_at = playlist_item->indexOfChild(target);
        if (position.y() > song_tree_widget_->visualItemRect(target).center().y())
        {
            ++insert_at;
        }
    }
    const qint64 playlist_id = playlist_item->data(0, Qt::UserRole).toLongLong();
    // 等拖动流程结束后再重建节点。
    QTimer::singleShot(0, this, [this, playlist_id, insert_at] { transfer_selected_songs(playlist_id, song_transfer::move, insert_at); });
}

void playlist_window::handle_file_drop(const QList<QUrl>& urls, const QPoint& position)
{
    QTreeWidgetItem* target = song_tree_widget_->itemAt(position);
    if (target == nullptr) target = song_tree_widget_->currentItem();
    if (target == nullptr) target = song_tree_widget_->topLevelItem(0);
    if (target == nullptr)
    {
        return;
    }
    const qint64 playlist_id = (target->parent() != nullptr ? target->parent() : target)->data(0, Qt::UserRole).toLongLong();

    QStringList files;
    for (const QUrl& url : urls)
    {
        const QFileInfo info(url.toLocalFile());
        if (info.isDir())
        {
            files.append(audio_files_in_folder(info.absoluteFilePath()));
        }
        else if (info.isFile() && QDir::match(kAudioFilePatterns, info.fileName()))
        {
            files.append(info.absoluteFilePath());
        }
    }
    // 拖放结束后再弹出提示，避免阻塞拖动来源程序。
    QTimer::singleShot(0, this, [this, playlist_id, files]
    {
        if (files.isEmpty())
        {
            QMessageBox::information(this, "没有可添加的音乐", "拖入的文件或文件夹中没有支持的音频文件。");
            return;
        }
        add_files_to_playlist(playlist_id, files);
    });
}

void playlist_window::on_cleanup_invalid_action()
{
    QMap<qint64, Playlist> changes;
    int removed = 0;
    for (const auto& summary : playlist_manager_->get_all_playlists())
    {
        Playlist playlist = playlist_manager_->get_playlist_by_id(summary.id);
        const auto last = std::remove_if(playlist.songs.begin(), playlist.songs.end(),
                                         [](const Song& song) { return !QFileInfo(song.file_path).isFile(); });
        const auto count = static_cast<int>(std::distance(last, playlist.songs.end()));
        if (count > 0)
        {
            playlist.songs.erase(last, playlist.songs.end());
            changes.insert(playlist.id, playlist);
            removed += count;
        }
    }

    if (removed == 0)
    {
        QMessageBox::information(this, "没有失效文件", "当前歌单没有需要清理的失效音乐文件。");
        return;
    }

    const QString message = QString("将从所有歌单移除 %1 条失效记录。\n此操作只修改程序中的歌单，不会删除磁盘上的文件。是否继续？").arg(removed);
    if (!confirm_action(this, "清理失效文件", message, "移除"))
    {
        return;
    }
    if (!playlist_manager_->save_playlists(changes))
    {
        QMessageBox::warning(this, "清理失败", "歌单更改未能保存，请检查数据库权限后重试。");
    }
}

void playlist_window::on_sort_playlist_action()
{
    if (context_menu_item_ == nullptr || context_menu_item_->parent() != nullptr)
    {
        return;
    }
    const qint64 playlist_id = context_menu_item_->data(0, Qt::UserRole).toLongLong();
    if (!playlist_manager_->sort_playlist(playlist_id))
    {
        QMessageBox::warning(this, "保存失败", "歌单修改未能保存，请检查磁盘空间和文件访问权限后重试。");
        return;
    }
}

void playlist_window::on_tree_item_double_clicked(QTreeWidgetItem* item, int column)
{
    (void)column;
    if (current_mode_ == playback_mode::Shuffle && item != nullptr && item->parent() != nullptr)
    {
        generate_shuffled_list(item->parent(), item->parent()->indexOfChild(item));
        current_shuffle_index_ = 0;
    }
    play_song_item(item, true);
}

void playlist_window::on_next_requested()
{
    LOG_INFO("请求下一首 mode {}", playback_mode_name(current_mode_));
    if (!library_queue_.isEmpty())
    {
        step_library_queue(1);
        return;
    }
    if (currently_playing_item_ == nullptr)
    {
        if (detached_index_ < 0)
        {
            play_first_song_in_list();
        }
        else if (QTreeWidgetItem* next_item = detached_neighbor(1))
        {
            on_tree_item_double_clicked(next_item, 0);
        }
        return;
    }

    if (current_mode_ == playback_mode::Shuffle)
    {
        QTreeWidgetItem* playlist_item = currently_playing_item_->parent();
        if (playlist_item == nullptr)
        {
            return;
        }

        if (shuffled_indices_.isEmpty() || current_shuffle_index_ < 0)
        {
            const int current_song_index = playlist_item->indexOfChild(currently_playing_item_);
            generate_shuffled_list(playlist_item, current_song_index);
            current_shuffle_index_ = 0;
        }
        if (shuffled_indices_.isEmpty())
        {
            return;
        }
        current_shuffle_index_++;
        if (current_shuffle_index_ >= shuffled_indices_.size())
        {
            generate_shuffled_list(playlist_item);
            current_shuffle_index_ = 0;
            // 新一轮不以刚播完的歌曲开头。
            const int current_song_index = playlist_item->indexOfChild(currently_playing_item_);
            if (shuffled_indices_.size() > 1 && shuffled_indices_.first() == current_song_index)
            {
                const auto swap_index = 1 + QRandomGenerator::global()->bounded(static_cast<int>(shuffled_indices_.size()) - 1);
                shuffled_indices_.swapItemsAt(0, swap_index);
            }
        }
        if (shuffled_indices_.isEmpty())
        {
            return;
        }
        const int next_song_index = shuffled_indices_.at(current_shuffle_index_);
        QTreeWidgetItem* next_item = playlist_item->child(next_song_index);
        play_song_item(next_item, true);
        return;
    }

    QTreeWidgetItem* parent_playlist = currently_playing_item_->parent();
    if (parent_playlist == nullptr)
    {
        return;
    }

    QTreeWidgetItem* next_item = parent_playlist->child(parent_playlist->indexOfChild(currently_playing_item_) + 1);

    if (next_item == nullptr || next_item->parent() != parent_playlist)
    {
        if (current_mode_ == playback_mode::ListLoop)
        {
            next_item = parent_playlist->child(0);
        }
        else
        {
            return;
        }
    }

    if (next_item != nullptr && next_item->parent() != nullptr)
    {
        song_tree_widget_->setCurrentItem(next_item);
        on_tree_item_double_clicked(next_item, 0);
    }
}

void playlist_window::on_previous_requested()
{
    LOG_INFO("请求上一首 mode {}", playback_mode_name(current_mode_));
    if (!library_queue_.isEmpty())
    {
        step_library_queue(-1);
        return;
    }
    if (currently_playing_item_ == nullptr)
    {
        if (detached_index_ < 0)
        {
            play_first_song_in_list();
        }
        else if (QTreeWidgetItem* previous_item = detached_neighbor(-1))
        {
            on_tree_item_double_clicked(previous_item, 0);
        }
        return;
    }

    if (current_mode_ == playback_mode::Shuffle)
    {
        QTreeWidgetItem* playlist_item = currently_playing_item_->parent();
        if (playlist_item == nullptr || shuffled_indices_.isEmpty())
        {
            return;
        }
        current_shuffle_index_--;
        if (current_shuffle_index_ < 0)
        {
            current_shuffle_index_ = static_cast<int>(shuffled_indices_.size()) - 1;
        }
        if (shuffled_indices_.isEmpty())
        {
            return;
        }
        const int prev_song_index = shuffled_indices_.at(current_shuffle_index_);
        QTreeWidgetItem* prev_item = playlist_item->child(prev_song_index);
        play_song_item(prev_item, true);
        return;
    }

    QTreeWidgetItem* parent_playlist = currently_playing_item_->parent();
    if (parent_playlist == nullptr)
    {
        return;
    }

    QTreeWidgetItem* prev_item = parent_playlist->child(parent_playlist->indexOfChild(currently_playing_item_) - 1);

    if (prev_item == nullptr || prev_item->parent() != parent_playlist)
    {
        if (current_mode_ == playback_mode::ListLoop)
        {
            prev_item = parent_playlist->child(parent_playlist->childCount() - 1);
        }
        else
        {
            return;
        }
    }

    if (prev_item != nullptr && prev_item->parent() != nullptr)
    {
        song_tree_widget_->setCurrentItem(prev_item);
        on_tree_item_double_clicked(prev_item, 0);
    }
}

void playlist_window::handle_playback_finished()
{
    LOG_INFO("自然播完 mode {}", playback_mode_name(current_mode_));
    switch (current_mode_)
    {
        case playback_mode::ListLoop:
        case playback_mode::Shuffle:
            on_next_requested();
            break;

        case playback_mode::SingleLoop:
            if (!current_playing_file_path_.isEmpty())
            {
                controller_->play_file(current_playing_file_path_);
            }
            break;

        case playback_mode::Sequential:
            if (!library_queue_.isEmpty())
            {
                if (!step_library_queue(1)) on_stop_requested();
                return;
            }
            if (currently_playing_item_ == nullptr)
            {
                QTreeWidgetItem* next_item = detached_index_ >= 0 ? detached_neighbor(1) : nullptr;
                if (next_item == nullptr)
                {
                    on_stop_requested();
                    return;
                }
                on_tree_item_double_clicked(next_item, 0);
                return;
            }

            QTreeWidgetItem* playlist_item = currently_playing_item_->parent();
            if (playlist_item != nullptr)
            {
                int current_index = playlist_item->indexOfChild(currently_playing_item_);
                int song_count = playlist_item->childCount();
                if (current_index == song_count - 1)
                {
                    on_stop_requested();
                }
                else
                {
                    on_next_requested();
                }
            }
            else
            {
                on_stop_requested();
            }
            break;
    }
}

void playlist_window::clear_playing_indicator()
{
    if (currently_playing_item_ != nullptr)
    {
        clear_playing_item_visual_state(currently_playing_item_);
        currently_playing_item_ = nullptr;
    }
}

bool playlist_window::play_first_song_in_list()
{
    for (int i = 0; i < song_tree_widget_->topLevelItemCount(); ++i)
    {
        auto* playlist_item = song_tree_widget_->topLevelItem(i);
        if (playlist_item != nullptr && playlist_item->childCount() > 0)
        {
            on_tree_item_double_clicked(playlist_item->child(0), 0);
            return true;
        }
    }
    const QStringList songs = library_view_->song_paths();
    if (songs.isEmpty()) return false;
    play_library_song(songs.first());
    return true;
}
