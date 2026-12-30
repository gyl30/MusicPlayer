#ifndef PLAYBACK_SESSION_H
#define PLAYBACK_SESSION_H

#include <QObject>
#include <optional>
#include "playback_queue.h"

class playback_library;
class playback_controller;
class playlist_manager;

class playback_session final : public QObject
{
    Q_OBJECT

   public:
    playback_session(playlist_manager* manager, playback_controller* controller, QObject* parent);
    void set_review(bool on);
    void set_mode(playback_mode mode);
    void choose(const QString& path, playback_queue::start how = playback_queue::start::play);
    bool select_playlist(qint64 id, int row);
    bool select_first();
    bool resume();
    void stop();
    playback_queue::action advance(playback_queue::request reason);
    void revoke();

    playback_queue queue;

   signals:
    void first_ready();
    void step_ready(playback_queue::request reason);
    void restored_removed();

   private:
    bool pending() const;
    void cancel();
    void clear_step() { pending_step_.reset(); }
    void library_order_ready(const QList<track_id>& tracks);
    void resume_step();
    playlist_manager* manager_;
    playback_controller* controller_;
    playback_library* library_;
    std::optional<playback_queue::request> pending_step_;
    bool preload_requested_ = false;
};
#endif
