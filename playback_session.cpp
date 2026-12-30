#include "playback_session.h"
#include "analysis/library_analysis.h"
#include "playback_controller.h"
#include "playback_library.h"
#include "playlist_manager.h"
#include "track_paths.h"

#include <utility>

namespace
{
constexpr qint64 kPreloadAfterMs = 80;
}

playback_session::playback_session(playlist_manager* manager, playback_controller* controller, QObject* parent)
    : QObject(parent), queue(manager->paths()), manager_(manager), controller_(controller), library_(new playback_library(manager))
{
    connect(library_, &playback_library::ready, this, &playback_session::library_order_ready);
    connect(manager_->paths().get(), &track_paths::loaded, this, &playback_session::resume_step);
    connect(manager_, &playlist_manager::songs_about_to_be_removed, this, [this](const QStringList& paths)
    {
        // 数据库提交期间音频线程可能已开始播放下一首。
        if (preload_requested_ && paths.contains(queue.next_path())) revoke();
    });
    connect(manager_, &playlist_manager::library_changed, this, [this]
    {
        if (!queue.in_library()) return;
        revoke();
        if (queue.restored() && !manager_->paths()->id(queue.path())) emit restored_removed();
    });
    connect(controller_, &playback_controller::playback_started, this, [this] { preload_requested_ = false; });
    connect(controller_, &playback_controller::seek_completed, this, [this] { preload_requested_ = false; });
    connect(controller_, &playback_controller::playback_paused, this, &playback_session::clear_step);
    connect(controller_, &playback_controller::progress_updated, this, [this](qint64 current, qint64 total)
    {
        if (preload_requested_ || queue.restored() || pending() || total <= 0 || (current < kPreloadAfterMs && total >= 1000)) return;
        preload_requested_ = true;
        controller_->prepare_next(queue.next_path());
    });
    connect(controller_, &playback_controller::approaching_end, this, [this]
    {
        if (pending()) return;
        const auto path = queue.next_path();
        if (!path.isEmpty()) controller_->confirm_next(path, manager_->analysis()->gain(path));
    });
}

void playback_session::revoke()
{
    controller_->prepare_next({});
    preload_requested_ = false;
}

void playback_session::set_review(bool on)
{
    library_->set_review(on);
}

void playback_session::set_mode(playback_mode mode)
{
    revoke();
    clear_step();
    queue.set_mode(mode);
    if (queue.in_library()) library_->request();
}

void playback_session::choose(const QString& path, playback_queue::start how)
{
    clear_step();
    queue.select_path(path, how);
    if (queue.in_library()) library_->request();
    else library_->cancel();
}

void playback_session::cancel()
{
    clear_step();
    library_->cancel();
}

bool playback_session::select_playlist(qint64 id, int row)
{
    if (!queue.select_playlist(id, row)) return false;
    cancel();
    return true;
}

bool playback_session::select_first()
{
    cancel();
    if (queue.select_first()) emit first_ready();
    else
    {
        queue.stop();
        library_->request();
    }
    return library_->pending() || !queue.path().isEmpty();
}

bool playback_session::resume()
{
    clear_step();
    return queue.resume();
}

void playback_session::stop()
{
    cancel();
    preload_requested_ = false;
    queue.stop();
}

bool playback_session::pending() const
{
    return library_->pending() || manager_->paths()->loading();
}

playback_queue::action playback_session::advance(playback_queue::request reason)
{
    if (queue.path().isEmpty() || !pending()) return queue.advance(reason);
    pending_step_ = reason;
    return playback_queue::action::unchanged;
}

void playback_session::resume_step()
{
    if (pending()) return;
    if (const auto step = std::exchange(pending_step_, {})) emit step_ready(*step);
}

void playback_session::library_order_ready(const QList<track_id>& tracks)
{
    if (queue.path().isEmpty())
    {
        if (tracks.isEmpty()) return;
        const auto first = manager_->paths()->path(tracks.first());
        if (first.isEmpty()) return;
        queue.select_path(first);
        if (queue.in_library()) queue.set_library_order(tracks);
        emit first_ready();
        return;
    }
    queue.set_library_order(tracks);
    preload_requested_ = false;
    resume_step();
}
