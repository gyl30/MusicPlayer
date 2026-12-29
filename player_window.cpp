#include <QGridLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QSlider>
#include <QPushButton>
#include <QLabel>
#include <QFileInfo>
#include <QBuffer>
#include <QImageReader>
#include <QSettings>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QResizeEvent>
#include <QFontMetrics>
#include <QEvent>
#include <QColor>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPixmap>
#include <QPainter>
#include <QPainterPath>
#include <limits>
#include <utility>

#include "app_theme.h"
#include "default_cover.h"
#include "volumemeter.h"
#include "player_window.h"
#include "playlist_window.h"
#include "scrolling_text_label.h"
#include "playback_controller.h"
#include "song_delegate.h"
#include "themed_icon.h"

namespace
{
// 播放区窄于该宽度时，封面右侧放不下整行按钮，改用紧凑模式：按钮在封面下方单独一行。
constexpr int kCompactWidth = 500;
constexpr int kCoverSize = 160;
constexpr int kCompactCoverSize = 104;
// 与各主题样式表中 #coverArtLabel 的圆角一致。
constexpr int kCoverRadius = 12;
constexpr int kClassicCoverRadius = 0;
// 紧凑模式的尺寸保证窗口最窄（340 像素）时播放键仍能居中。
constexpr int kControlSpacing = 6;
constexpr int kCompactControlSpacing = 2;
constexpr int kVolumeWidth = 80;
constexpr int kCompactVolumeWidth = 40;
}  // namespace

player_window::player_window(playback_controller* controller, playlist_window* main_wnd)
    : QWidget(main_wnd), controller_(controller)
{
    setup_ui();
    setup_connections();
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

player_window::~player_window() = default;

bool player_window::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == progress_slider_ && event->type() == QEvent::MouseButtonPress)
    {
        auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->button() == Qt::LeftButton)
        {
            QStyleOptionSlider option;
            option.initFrom(progress_slider_);
            option.orientation = progress_slider_->orientation();
            option.minimum = progress_slider_->minimum();
            option.maximum = progress_slider_->maximum();
            option.sliderPosition = progress_slider_->sliderPosition();
            option.sliderValue = progress_slider_->value();

            const QRect handle_rect =
                progress_slider_->style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, progress_slider_);
            if (!handle_rect.contains(mouse_event->pos()))
            {
                const int x = qBound(0, mouse_event->pos().x(), qMax(0, progress_slider_->width() - 1));
                const int target_value = QStyle::sliderValueFromPosition(progress_slider_->minimum(),
                                                                         progress_slider_->maximum(),
                                                                         x,
                                                                         qMax(1, progress_slider_->width() - 1),
                                                                         progress_slider_->invertedAppearance());
                progress_slider_->setValue(target_value);
                on_seek_requested();
                return true;
            }
        }
    }

    // 空格是窗口的播放快捷键，静音按钮获得焦点时改为触发按钮本身。
    if (watched == volume_button_ && event->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Space)
    {
        event->accept();
        return true;
    }

    return QWidget::eventFilter(watched, event);
}

void player_window::set_playback_mode(playback_mode mode)
{
    if (current_mode_ == mode)
    {
        update_playback_mode_button_style();
        return;
    }

    current_mode_ = mode;
    update_playback_mode_button_style();
    emit playback_mode_changed(current_mode_);
}

void player_window::restore_idle_state(const QString& file_path, qint64 position_ms, qint64 duration_ms)
{
    is_paused_ = false;
    play_pause_button_->setIcon(themed_icon(":/icons/play.svg"));
    set_track_title(QFileInfo(file_path).completeBaseName());
    set_artist_text("未知歌手");

    const qint64 safe_position_ms = qMax<qint64>(0, position_ms);
    const qint64 safe_duration_ms = qMax<qint64>(0, duration_ms);
    if (safe_duration_ms > 0)
    {
        progress_slider_->setRange(0, static_cast<int>(qMin<qint64>(safe_duration_ms, std::numeric_limits<int>::max())));
        const qint64 slider_max = static_cast<qint64>(progress_slider_->maximum());
        progress_slider_->setValue(static_cast<int>(qBound<qint64>(qint64{0}, safe_position_ms, slider_max)));
    }
    else
    {
        progress_slider_->setRange(0, 100);
        progress_slider_->setValue(0);
    }

    duration_label_->setText(format_duration_ms(safe_duration_ms));
    set_time_text(format_position_ms(safe_position_ms));
    cover_file_path_ = file_path;
    controller_->load_track_info(file_path);
}

void player_window::setup_ui()
{
    setObjectName("playerView");
    setProperty("compact", true);
    root_layout_ = new QVBoxLayout(this);
    root_layout_->setContentsMargins(6, 6, 6, 8);
    root_layout_->setSpacing(12);
    auto* info = new QHBoxLayout();
    info->setSpacing(14);
    cover_art_label_ = new QLabel(this);
    cover_art_label_->setObjectName("coverArtLabel");
    cover_art_label_->setFixedSize(kCompactCoverSize, kCompactCoverSize);
    cover_art_label_->setAlignment(Qt::AlignCenter);
    clear_cover_art();
    info->addWidget(cover_art_label_);
    details_layout_ = new QVBoxLayout();
    details_layout_->setSpacing(2);
    track_title_label_ = new scrolling_text_label(this);
    track_title_label_->setObjectName("trackTitleLabel");
    track_title_label_->setMinimumWidth(0);
    track_title_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    track_title_label_->setText("欢迎使用");
    details_layout_->addWidget(track_title_label_);
    artist_label_ = new QLabel("本地音乐", this);
    artist_label_->setObjectName("artistLabel");
    artist_label_->setTextFormat(Qt::PlainText);
    artist_label_->setMinimumWidth(0);
    artist_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    details_layout_->addWidget(artist_label_);
    album_label_ = new QLabel(this);
    album_label_->setObjectName("albumLabel");
    album_label_->setTextFormat(Qt::PlainText);
    album_label_->setMinimumWidth(0);
    album_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    details_layout_->addWidget(album_label_);
    // 从右向左书写的文字也与歌名左对齐。
    for (auto* label : {artist_label_, album_label_}) label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter | Qt::AlignAbsolute);
    info->addLayout(details_layout_, 1);
    root_layout_->addLayout(info);

    progress_slider_ = new QSlider(Qt::Horizontal, this);
    progress_slider_->setObjectName("progressSlider");
    progress_slider_->setRange(0, 100);
    progress_slider_->setFixedHeight(20);
    progress_slider_->setFocusPolicy(Qt::NoFocus); // suppress the persistent focus rectangle; mouse seeking remains enabled
    progress_slider_->setAccessibleName("播放进度");
    progress_slider_->installEventFilter(this);
    time_label_ = new QLabel("0:00", this);
    time_label_->setObjectName("timeLabel");
    duration_label_ = new QLabel("--:--", this);
    duration_label_->setObjectName("durationLabel");
    progress_layout_ = new QGridLayout();
    progress_layout_->setHorizontalSpacing(8);
    progress_layout_->setVerticalSpacing(2);
    progress_layout_->setColumnStretch(1, 1);
    details_layout_->addLayout(progress_layout_);

    controls_ = new QWidget(this);
    controls_->setObjectName("controlsContainer");
    auto* row = new QHBoxLayout(controls_);
    row->setContentsMargins(0, 2, 0, 0);
    row->setSpacing(0);
    row->addStretch();
    controls_layout_ = new QHBoxLayout();
    row->addLayout(controls_layout_);
    shuffle_button_ = new QPushButton(themed_icon(":/icons/repeat.svg"), "", controls_);
    shuffle_button_->setObjectName("modeButton");
    prev_button_ = new QPushButton(themed_icon(":/icons/previous.svg"), "", controls_);
    play_pause_button_ = new QPushButton(themed_icon(":/icons/play.svg"), "", controls_);
    play_pause_button_->setObjectName("playPauseButton");
    next_button_ = new QPushButton(themed_icon(":/icons/next.svg"), "", controls_);
    stop_button_ = new QPushButton(themed_icon(":/icons/stop.svg"), "", controls_);
    stop_button_->setObjectName("stopButton");
    stop_button_->setToolTip("停止");
    prev_button_->setToolTip("上一首");
    play_pause_button_->setToolTip("播放/暂停");
    next_button_->setToolTip("下一首");
    update_playback_mode_button_style();
    for (auto* button : {shuffle_button_, prev_button_, play_pause_button_, next_button_, stop_button_})
    {
        button->setAccessibleName(button->toolTip());
        controls_layout_->addWidget(button);
    }
    auto* volume_row = new QHBoxLayout();
    volume_row->setSpacing(2);
    volume_row->addStretch();
    volume_button_ = new QPushButton(controls_);
    volume_button_->setObjectName("volumeButton");
    volume_button_->installEventFilter(this);
    volume_row->addWidget(volume_button_);
    volume_meter_ = new volume_meter(controls_);
    volume_meter_->setObjectName("volumeMeter");
    volume_meter_->setRange(0, 100);
    QSettings settings("MusicPlayer", "MusicPlayer");
    const auto saved_volume = [&settings](const QString& key)
    {
        bool ok = false;
        const int volume = settings.value(key).toInt(&ok);
        return ok ? volume : 80;
    };
    volume_meter_->setValue(qBound(0, saved_volume("playback/volume"), 100));
    unmuted_volume_ = volume_meter_->value() > 0 ? volume_meter_->value() : qBound(1, saved_volume("playback/unmutedVolume"), 100);
    update_volume_button();
    volume_meter_->setFixedSize(kCompactVolumeWidth, 24);
    volume_meter_->setOrientation(Qt::Horizontal);
    volume_meter_->setAccessibleName("音量");
    volume_meter_->setToolTip("音量：方向键或滚轮调整，Home 静音，End 最大");
    volume_row->addWidget(volume_meter_);
    row->addLayout(volume_row, 1);
    arrange(true);
}

void player_window::arrange(bool compact)
{
    for (auto* widget : {static_cast<QWidget*>(progress_slider_), static_cast<QWidget*>(time_label_), static_cast<QWidget*>(duration_label_)})
    {
        progress_layout_->removeWidget(widget);
    }
    root_layout_->removeWidget(controls_);
    details_layout_->removeWidget(controls_);
    if (compact)
    {
        // 时间在进度条下方，按钮在封面下方单独一行。
        progress_layout_->addWidget(progress_slider_, 0, 0, 1, 3);
        progress_layout_->addWidget(time_label_, 1, 0);
        progress_layout_->addWidget(duration_label_, 1, 2);
        root_layout_->addWidget(controls_);
    }
    else
    {
        // 时间在进度条两侧，按钮在封面右侧，省出的高度留给歌曲列表。
        progress_layout_->addWidget(time_label_, 0, 0);
        progress_layout_->addWidget(progress_slider_, 0, 1);
        progress_layout_->addWidget(duration_label_, 0, 2);
        details_layout_->addWidget(controls_);
    }
    // 紧凑模式下左侧空白与右侧音量区平分剩余宽度，使播放键居中；否则按钮与歌名左对齐。
    static_cast<QHBoxLayout*>(controls_->layout())->setStretch(0, compact ? 1 : 0);
    controls_layout_->setSpacing(compact ? kCompactControlSpacing : kControlSpacing);
    volume_meter_->setFixedWidth(compact ? kCompactVolumeWidth : kVolumeWidth);
}

void player_window::setup_connections()
{
    connect(progress_slider_, &QSlider::sliderReleased, this, &player_window::on_seek_requested);
    connect(progress_slider_, &QSlider::sliderPressed, this, [this] { is_slider_pressed_ = true; });
    connect(progress_slider_,
            &QSlider::sliderMoved,
            this,
            [this](int position_ms) { set_time_text(format_position_ms(position_ms)); });

    connect(play_pause_button_, &QPushButton::clicked, this, &player_window::on_play_pause_clicked);
    connect(next_button_, &QPushButton::clicked, this, &player_window::on_next_clicked);
    connect(prev_button_, &QPushButton::clicked, this, &player_window::on_prev_clicked);
    connect(stop_button_, &QPushButton::clicked, this, &player_window::on_stop_clicked);
    connect(shuffle_button_, &QPushButton::clicked, this, &player_window::on_playback_mode_clicked);
    connect(volume_meter_, &volume_meter::value_changed, this, &player_window::on_volume_changed);
    connect(volume_button_, &QPushButton::clicked, this, &player_window::on_mute_clicked);

    connect(controller_, &playback_controller::track_info_ready, this, &player_window::update_track_info);
    connect(controller_, &playback_controller::playback_started, this, &player_window::on_playback_started);
    connect(controller_, &playback_controller::progress_updated, this, &player_window::update_progress);
    connect(controller_,
            &playback_controller::seek_completed,
            this,
            [this](qint64 actual_ms)
            {
                const qint64 safe_actual_ms = qMax<qint64>(0, actual_ms);
                const qint64 slider_min = static_cast<qint64>(progress_slider_->minimum());
                const qint64 slider_max = static_cast<qint64>(progress_slider_->maximum());
                progress_slider_->setValue(static_cast<int>(qBound<qint64>(slider_min, safe_actual_ms, slider_max)));
                set_time_text(format_position_ms(safe_actual_ms));
            });
    connect(controller_, &playback_controller::playback_error, this, &player_window::handle_playback_error);
    connect(controller_, &playback_controller::file_unavailable, this, [this](const QString& file_path)
    {
        // 文件不可用时不会发出 playback_started，界面上还是上一首。
        reset_ui();
        set_track_title(QFileInfo(file_path).completeBaseName());
        handle_playback_error("音乐文件不存在或无法访问", file_path);
    });
    connect(controller_, &playback_controller::metadata_ready, this, &player_window::on_metadata_updated);
    connect(controller_, &playback_controller::cover_art_ready, this, &player_window::on_cover_art_updated);
    connect(controller_, &playback_controller::playback_finished, this, &player_window::on_playback_finished);
    connect(controller_, &playback_controller::playback_paused, this, &player_window::on_playback_paused);

    controller_->set_volume(volume_meter_->value());
}

void player_window::reset_ui()
{
    is_paused_ = false;
    play_pause_button_->setIcon(themed_icon(":/icons/play.svg"));
    clear_cover_art();
    set_track_title("欢迎使用");
    set_time_text("0:00");
    duration_label_->setText("--:--");
    set_artist_text("本地音乐");
    album_label_->clear();
    album_label_->setToolTip({});
    progress_slider_->setRange(0, 100);
    progress_slider_->setValue(0);
}

void player_window::on_playback_stopped()
{
    reset_ui();
}

void player_window::on_playback_finished() { reset_ui(); }

void player_window::on_playback_paused(bool is_paused)
{
    is_paused_ = is_paused;
    play_pause_button_->setIcon(is_paused_ ? themed_icon(":/icons/play.svg") : themed_icon(":/icons/pause.svg"));
}

void player_window::on_play_pause_clicked()
{
    if (!controller_->is_media_loaded())
    {
        emit play_requested();
        return;
    }
    controller_->pause_resume();
}

void player_window::on_next_clicked() { emit next_requested(); }

void player_window::on_prev_clicked() { emit previous_requested(); }

void player_window::on_stop_clicked() { emit stop_requested(); }

void player_window::on_volume_changed(int value)
{
    QSettings settings("MusicPlayer", "MusicPlayer");
    settings.setValue("playback/volume", value);
    // 拖到 0 途中经过的音量不算静音前的音量。
    if (value > 0 && !volume_meter_->is_dragging())
    {
        unmuted_volume_ = value;
        settings.setValue("playback/unmutedVolume", value);
    }

    controller_->set_volume(value);
    update_volume_button();
}

void player_window::on_mute_clicked()
{
    volume_meter_->setValue(volume_meter_->value() > 0 ? 0 : unmuted_volume_);
    on_volume_changed(volume_meter_->value());
}

void player_window::update_volume_button()
{
    const bool muted = volume_meter_->value() == 0;
    volume_button_->setIcon(themed_icon(muted ? ":/icons/volume-muted.svg" : ":/icons/volume.svg"));
    volume_button_->setToolTip(muted ? "取消静音" : "静音");
    volume_button_->setAccessibleName(volume_button_->toolTip());
}

void player_window::on_playback_started(const QString& file_path, const QString& file_name)
{
    reset_ui();
    cover_file_path_ = file_path;
    is_paused_ = false;
    play_pause_button_->setIcon(themed_icon(":/icons/pause.svg"));
    set_track_title(QFileInfo(file_name).completeBaseName());
    set_artist_text("未知歌手");
    setWindowTitle(file_name);
}

void player_window::on_cover_art_updated(const QByteArray& image_data)
{
    QBuffer data;
    data.setData(image_data);
    data.open(QIODevice::ReadOnly);
    QImageReader reader(&data);
    // 短边保留最大显示尺寸的四倍，兼顾高分屏和切换布局时的居中裁切。
    constexpr int side = kCoverSize * 4;
    const QSize size = reader.size();
    if (qMin(size.width(), size.height()) > side)
        reader.setScaledSize(size.scaled(side, side, Qt::KeepAspectRatioByExpanding));
    QImage cover = reader.read();
    if (cover.isNull()) cover = default_cover(cover_file_path_);
    cover_pixmap_ = QPixmap::fromImage(std::move(cover));

    refresh_cover_art();
    emit cover_changed(cover_pixmap_.toImage());
}

void player_window::on_playback_mode_clicked()
{
    switch (current_mode_)
    {
        case playback_mode::ListLoop:
            current_mode_ = playback_mode::SingleLoop;
            break;
        case playback_mode::SingleLoop:
            current_mode_ = playback_mode::Shuffle;
            break;
        case playback_mode::Shuffle:
            current_mode_ = playback_mode::Sequential;
            break;
        case playback_mode::Sequential:
            current_mode_ = playback_mode::ListLoop;
            break;
    }
    update_playback_mode_button_style();
    emit playback_mode_changed(current_mode_);
}

void player_window::update_playback_mode_button_style()
{
    switch (current_mode_)
    {
        case playback_mode::ListLoop:
            shuffle_button_->setIcon(themed_icon(":/icons/repeat.svg"));
            shuffle_button_->setToolTip("列表循环");
            break;
        case playback_mode::SingleLoop:
            shuffle_button_->setIcon(themed_icon(":/icons/repeat-one.svg"));
            shuffle_button_->setToolTip("单曲循环");
            break;
        case playback_mode::Shuffle:
            shuffle_button_->setIcon(themed_icon(":/icons/shuffle.svg"));
            shuffle_button_->setToolTip("随机播放");
            break;
        case playback_mode::Sequential:
            shuffle_button_->setIcon(themed_icon(":/icons/sequential.svg"));
            shuffle_button_->setToolTip("顺序播放");
            break;
    }
    shuffle_button_->setAccessibleName(shuffle_button_->toolTip());
}

void player_window::update_track_info(qint64 duration_ms)
{
    duration_label_->setText(format_duration_ms(duration_ms));
    progress_slider_->setRange(0, static_cast<int>(qBound(qint64{1}, duration_ms, qint64{std::numeric_limits<int>::max()})));
    progress_slider_->setValue(0);
    set_time_text(format_position_ms(0));
}

void player_window::update_progress(qint64 current_ms, qint64 /*total_ms*/)
{
    // 拖动进度条时显示拖动目标时间。
    if (is_slider_pressed_)
    {
        return;
    }
    progress_slider_->setValue(static_cast<int>(current_ms));
    set_time_text(format_position_ms(current_ms));
}

void player_window::handle_playback_error(const QString& error_message, const QString& detail)
{
    // 出错后播放已停止。
    is_paused_ = false;
    play_pause_button_->setIcon(themed_icon(":/icons/play.svg"));
    set_artist_text(error_message, detail.isEmpty() ? error_message : error_message + "\n" + detail, true);
}

void player_window::on_metadata_updated(const QMap<QString, QString>& metadata)
{
    QString title = metadata.value("title");
    QString artist = metadata.value("artist");
    set_artist_text(artist.isEmpty() ? "未知歌手" : artist, artist);
    QStringList extra;
    if (!metadata.value("album").isEmpty()) extra << metadata.value("album");
    if (!metadata.value("date").isEmpty()) extra << metadata.value("date");
    album_label_->setText(extra.join(" · ").simplified());
    album_label_->setToolTip(album_label_->text());
    if (!title.isEmpty()) set_track_title(title);
}

void player_window::set_track_title(const QString& title)
{
    track_title_label_->setToolTip(title);
    // 标签中可能带换行，每项只占一行。
    track_title_label_->setText(title.simplified());
}

void player_window::set_artist_text(const QString& text, const QString& tool_tip, bool error)
{
    artist_label_->setText(text.simplified());
    artist_label_->setToolTip(tool_tip);
    if (artist_label_->property("error").toBool() != error)
    {
        artist_label_->setProperty("error", error);
        artist_label_->style()->unpolish(artist_label_);
        artist_label_->style()->polish(artist_label_);
    }
}

void player_window::clear_cover_art()
{
    cover_pixmap_ = QPixmap();
    refresh_cover_art();
    emit cover_changed({});
}

void player_window::refresh_cover_art()
{
    if (cover_pixmap_.isNull())
    {
        const int side = cover_art_label_->width() * 2 / 5;
        cover_art_label_->setPixmap(themed_icon(":/icons/song.svg").pixmap(QSize(side, side), devicePixelRatioF()));
        return;
    }
    const qreal ratio = devicePixelRatioF();
    QPixmap result(cover_art_label_->size() * ratio);
    result.setDevicePixelRatio(ratio);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath clip;
    const int radius = current_theme() == app_theme::xp || current_theme() == app_theme::mac ? kClassicCoverRadius : kCoverRadius;
    clip.addRoundedRect(QRectF(QPointF(), QSizeF(cover_art_label_->size())), radius, radius);
    painter.setClipPath(clip);
    const QPixmap scaled = cover_pixmap_.scaled(result.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    painter.drawPixmap(QRectF(QPointF(), QSizeF(cover_art_label_->size())), scaled,
                       QRectF((scaled.width() - result.width()) / 2.0, (scaled.height() - result.height()) / 2.0,
                              result.width(), result.height()));
    cover_art_label_->setPixmap(result);
}

void player_window::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    // 封面是固定位图，各主题的字体也不同，主题切换后重新生成封面并调整文字高度。
    if (event->type() == QEvent::StyleChange && track_title_label_ != nullptr)
    {
        refresh_cover_art();
        update_label_heights();
    }
}

void player_window::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    const bool compact = width() < kCompactWidth;
    if (property("compact").toBool() != compact)
    {
        setProperty("compact", compact);
        for (auto* child : findChildren<QWidget*>())
        {
            child->style()->unpolish(child);
            child->style()->polish(child);
        }
        arrange(compact);
    }
    update_label_heights();
    const int side = compact ? kCompactCoverSize : kCoverSize;
    if (cover_art_label_->width() != side)
    {
        cover_art_label_->setFixedSize(side, side);
        refresh_cover_art();
    }
}

void player_window::update_label_heights()
{
    // 中文使用的后备字体行高更大，固定高度后切换歌曲或显示错误时布局不会跳动。
    for (auto* label : {static_cast<QLabel*>(track_title_label_), artist_label_, album_label_})
    {
        label->ensurePolished();
        label->setFixedHeight(label->fontMetrics().size(Qt::TextSingleLine, "中g").height());
    }
}

void player_window::set_time_text(const QString& text)
{
    if (time_label_->text() == text)
    {
        return;
    }

    time_label_->setText(text);
}

void player_window::on_seek_requested()
{
    is_slider_pressed_ = false;
    if (controller_->is_media_loaded())
    {
        controller_->seek(progress_slider_->value());
    }
    else
    {
        progress_slider_->setValue(0);
    }
}
