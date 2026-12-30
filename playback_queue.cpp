#include "playback_queue.h"
#include "playlist_catalog.h"

#include <QRandomGenerator>
#include <QSet>
#include <algorithm>
#include <numeric>
#include <utility>

const QList<track_id>& playback_queue::tracks() const
{
    return playlist_id_ == -1 ? library_ : playlists_.constFind(playlist_id_).value();
}

void playback_queue::set_mode(playback_mode mode)
{
    mode_ = mode;
    cursor_ = index();
    order_.clear();
    if (mode_ == playback_mode::Shuffle && !detached_ && count() > 0) shuffle(round::from_current);
}

void playback_queue::position(qint64 id, int row)
{
    const bool start_order = !restored_ || detached_ || id == -1;
    playlist_id_ = id;
    cursor_ = row;
    detached_ = false;
    order_.clear();
    if (mode_ == playback_mode::Shuffle && start_order && row >= 0) shuffle(round::from_current);
}

bool playback_queue::select_playlist(qint64 id, int row)
{
    const auto list = playlists_.constFind(id);
    if (list == playlists_.cend() || row < 0 || row >= list->size()) return false;
    const auto song = playlist_catalog::read(list->at(row));
    if (!song) return false;
    path_ = song->file_path;
    restored_ = false;
    library_.clear();
    position(id, row);
    return true;
}

bool playback_queue::select_first()
{
    for (auto it = playlists_.cbegin(); it != playlists_.cend(); ++it)
        if (!it->isEmpty() && select_playlist(it.key(), 0)) return true;
    return false;
}

bool playback_queue::attach(track_id song)
{
    for (const auto id : playlist_catalog::playlist_ids(song))
    {
        const auto list = playlists_.constFind(id);
        if (list == playlists_.cend()) continue;
        const int row = static_cast<int>(list->indexOf(song));
        if (row < 0) continue;
        position(id, row);
        return true;
    }
    return false;
}

void playback_queue::select_path(const QString& path, start how)
{
    path_ = path;
    restored_ = how == start::restore;
    library_.clear();
    if (const auto id = playlist_catalog::song_id(path); id && attach(*id)) return;
    position(-1, -1);
}

void playback_queue::set_library_order(QList<track_id> tracks)
{
    library_ = std::move(tracks);
    const auto id = playlist_catalog::song_id(path_).value_or(-1);
    int row = static_cast<int>(library_.indexOf(id));
    if (row < 0)
    {
        library_.prepend(id);
        row = 0;
    }
    position(-1, row);
}

void playback_queue::replace_playlist(qint64 id, QList<track_id> tracks)
{
    auto& before = playlists_[id];
    const bool active = id == playlist_id_;
    const bool follow = active && !detached_;
    if (active)
    {
        int prefix = index();
        if (prefix > 0 && tracks.size() < before.size())
        {
            const QSet<track_id> remaining(tracks.cbegin(), tracks.cend());
            prefix = static_cast<int>(std::count_if(before.cbegin(), before.cbegin() + prefix,
                [&](track_id song) { return remaining.contains(song); }));
        }
        cursor_ = prefix;
        order_.clear();
        detached_ = true;
    }
    before = std::move(tracks);
    if (!detached_) return;
    const auto song = playlist_catalog::song_id(path_);
    if (!song) return;
    const int row = static_cast<int>(before.indexOf(*song));
    if (row >= 0) position(id, row);
    else if (follow) attach(*song);
}

playlist_edit playback_queue::patch_playlist(qint64 id, const playlist_delta& delta)
{
    auto& tracks = playlists_[id];
    playlist_edit edit{{}, delta.appended};
    if (delta.removed.size() == 1)
    {
        const int row = static_cast<int>(tracks.indexOf(delta.removed.first()));
        if (row >= 0)
        {
            edit.removed_rows.append(row);
            tracks.removeAt(row);
        }
    }
    else if (!delta.removed.isEmpty())
    {
        const QSet<track_id> removed(delta.removed.cbegin(), delta.removed.cend());
        int row = 0;
        tracks.removeIf([&](track_id song)
        {
            const bool erase = removed.contains(song);
            if (erase) edit.removed_rows.append(row);
            ++row;
            return erase;
        });
    }
    tracks.append(delta.appended);
    if (id == playlist_id_)
    {
        const int old = index();
        const auto& rows = edit.removed_rows;
        const auto it = std::lower_bound(rows.cbegin(), rows.cend(), old);
        cursor_ = old - static_cast<int>(it - rows.cbegin());
        order_.clear();
        if (!detached_ && (it == rows.cend() || *it != old)) position(id, cursor_);
        else detached_ = true;
    }
    if (detached_)
    {
        if (const auto song = playlist_catalog::song_id(path_)) attach(*song);
    }
    return edit;
}

bool playback_queue::resume()
{
    if (path_.isEmpty() || detached_) return false;
    restored_ = false;
    return true;
}

void playback_queue::stop()
{
    path_.clear();
    playlist_id_ = -1;
    library_.clear();
    order_.clear();
    cursor_ = -1;
    restored_ = false;
    detached_ = false;
}

void playback_queue::shuffle(round kind)
{
    const int current = index();
    order_.resize(count());
    std::iota(order_.begin(), order_.end(), 0);
    auto& random = *QRandomGenerator::global();
    if (kind == round::from_current)
    {
        order_.swapItemsAt(0, current);
        std::shuffle(order_.begin() + 1, order_.end(), random);
        cursor_ = 0;
        return;
    }
    std::shuffle(order_.begin(), order_.end(), random);
    if (count() > 1 && order_.first() == current)
        order_.swapItemsAt(0, 1 + random.bounded(count() - 1));
    cursor_ = static_cast<int>(order_.indexOf(current));
}

int playback_queue::neighbor(int from, int step) const
{
    if (count() == 0) return -1;
    const int next = detached_ && step > 0 ? from : from + step;
    if (next >= 0 && next < count()) return next;
    if (mode_ != playback_mode::ListLoop && mode_ != playback_mode::Shuffle) return -1;
    return step > 0 ? 0 : count() - 1;
}

QString playback_queue::path_at(int cursor) const
{
    const int row = order_.isEmpty() ? cursor : order_.at(cursor);
    const auto song = playlist_catalog::read(tracks().at(row));
    return song ? song->file_path : QString{};
}

QString playback_queue::next_path() const
{
    if (mode_ == playback_mode::SingleLoop)
        return !in_library() || playlist_catalog::song_id(path_) ? path_ : QString{};
    if (mode_ == playback_mode::Shuffle && !detached_ && order_.isEmpty()) return {};
    int next = cursor_;
    for (int tried = 0; tried < count(); ++tried)
    {
        next = neighbor(next, 1);
        if (next < 0 || (mode_ == playback_mode::Shuffle && !detached_ && next == 0)) break;
        const auto path = path_at(next);
        if (!path.isEmpty()) return path;
    }
    return {};
}

playback_queue::action playback_queue::advance(request reason)
{
    const bool finished = reason == request::finished;
    if (finished && mode_ == playback_mode::SingleLoop)
        return path_.isEmpty() ? action::unchanged : action::repeat;
    if (path_.isEmpty()) return action::first;
    const int step = reason == request::previous ? -1 : 1;
    if (mode_ == playback_mode::Shuffle && !detached_ && order_.isEmpty() && count() > 0)
    {
        if (step < 0) return action::unchanged;
        shuffle(round::from_current);
    }
    int cursor = cursor_;
    for (int tried = 0; tried < count(); ++tried)
    {
        cursor = neighbor(cursor, step);
        if (cursor < 0) break;
        if (!detached_ && mode_ == playback_mode::Shuffle && step > 0 && cursor == 0) shuffle(round::fresh);
        const auto path = path_at(cursor);
        if (path.isEmpty()) continue;
        path_ = path;
        cursor_ = cursor;
        restored_ = false;
        if (detached_)
        {
            detached_ = false;
            if (mode_ == playback_mode::Shuffle) shuffle(round::from_current);
        }
        return action::play;
    }
    return finished ? action::stop : action::unchanged;
}

bool playback_queue::rename_paths(const QMap<QString, QString>& renamed)
{
    if (renamed.isEmpty()) return false;
    const auto it = renamed.constFind(path_);
    if (it == renamed.cend()) return false;
    path_ = it.value();
    return true;
}
