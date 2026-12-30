#include "playback_queue.h"

#include <QRandomGenerator>
#include <algorithm>
#include <numeric>
#include <utility>

playback_queue::playback_queue(source songs) : songs_(std::move(songs)) {}

void playback_queue::set_mode(playback_mode mode)
{
    mode_ = mode;
    if (in_library())
    {
        build_library();
        return;
    }
    cursor_ = index();
    order_.clear();
    if (mode_ == playback_mode::Shuffle && !detached_ && count_ > 0) shuffle(round::from_current);
}

void playback_queue::select_playlist(playlist_position position, const QString& path, start how)
{
    path_ = path;
    restored_ = how == start::restore;
    attach(position);
}

void playback_queue::select_library(const QString& path, start how)
{
    path_ = path;
    restored_ = how == start::restore;
    playlist_id_ = -1;
    detached_ = false;
    build_library();
}

void playback_queue::build_library()
{
    library_ = songs_.library_paths();
    cursor_ = static_cast<int>(library_.indexOf(path_));
    if (cursor_ < 0)
    {
        library_.prepend(path_);
        cursor_ = 0;
    }
    count_ = static_cast<int>(library_.size());
    order_.clear();
    if (mode_ == playback_mode::Shuffle) shuffle(round::from_current);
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
    count_ = 0;
    cursor_ = -1;
    restored_ = false;
    detached_ = false;
}

void playback_queue::shuffle(round kind)
{
    const int current = index();
    order_.resize(count_);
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
    if (count_ > 1 && order_.first() == current)
        order_.swapItemsAt(0, 1 + random.bounded(count_ - 1));
    cursor_ = static_cast<int>(order_.indexOf(current));
}

int playback_queue::neighbor(int from, int step) const
{
    if (count_ == 0) return -1;
    const int next = detached_ && step > 0 ? from : from + step;
    if (next >= 0 && next < count_) return next;
    if (mode_ != playback_mode::ListLoop && mode_ != playback_mode::Shuffle) return -1;
    return step > 0 ? 0 : count_ - 1;
}

QString playback_queue::path_at(int cursor) const
{
    const int row = order_.isEmpty() ? cursor : order_.at(cursor);
    return in_library() ? library_.at(row) : songs_.playlist_path(playlist_id_, row);
}

QString playback_queue::next_path() const
{
    if (mode_ == playback_mode::SingleLoop) return path_;
    if (mode_ == playback_mode::Shuffle && !detached_ && (order_.isEmpty() || cursor_ + 1 == count_)) return {};
    const int next = neighbor(cursor_, 1);
    return next < 0 ? QString{} : path_at(next);
}

playback_queue::action playback_queue::advance(request reason)
{
    const bool finished = reason == request::finished;
    if (finished && mode_ == playback_mode::SingleLoop)
        return path_.isEmpty() ? action::unchanged : action::repeat;
    if (path_.isEmpty()) return action::first;
    const int step = reason == request::previous ? -1 : 1;
    if (mode_ == playback_mode::Shuffle && !detached_ && order_.isEmpty() && count_ > 0)
    {
        if (step < 0) return action::unchanged;
        shuffle(round::from_current);
    }
    int cursor = cursor_;
    for (int tried = 0; tried < count_; ++tried)
    {
        cursor = neighbor(cursor, step);
        if (cursor < 0) break;
        if (!detached_ && mode_ == playback_mode::Shuffle && step > 0 && cursor == 0) shuffle(round::fresh);
        const auto path = path_at(cursor);
        if (in_library() && !songs_.library_contains(path)) continue;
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

void playback_queue::detach(int surviving_prefix, int count)
{
    detached_ = true;
    cursor_ = surviving_prefix;
    count_ = count;
    order_.clear();
}

void playback_queue::attach(playlist_position position)
{
    const bool start_order = !restored_ || detached_;
    library_.clear();
    playlist_id_ = position.id;
    cursor_ = position.index;
    count_ = position.count;
    detached_ = false;
    order_.clear();
    if (mode_ == playback_mode::Shuffle && start_order) shuffle(round::from_current);
}

bool playback_queue::rename_paths(const QMap<QString, QString>& renamed)
{
    if (renamed.isEmpty()) return false;
    for (auto& path : library_) path = renamed.value(path, path);
    const auto it = renamed.constFind(path_);
    if (it == renamed.cend()) return false;
    path_ = it.value();
    return true;
}

bool playback_queue::remove_library_path(const QString& path)
{
    const int removed = static_cast<int>(library_.indexOf(path));
    if (removed < 0) return false;
    library_.removeAt(removed);
    --count_;
    const int position = order_.isEmpty() ? removed : static_cast<int>(order_.indexOf(removed));
    if (position < cursor_) --cursor_;
    if (!order_.isEmpty())
    {
        order_.removeAt(position);
        for (int& row : order_) if (row > removed) --row;
    }
    return true;
}
