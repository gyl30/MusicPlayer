#include "playlist_search.h"
#include "music_library_view.h"
#include "playlist_model.h"

#include <QLineEdit>
#include <utility>

playlist_search::playlist_search(QLineEdit* input, playlist_view* lists, music_library_view* library)
    : QObject(input), input_(input), lists_(lists), library_(library)
{
    connect(input_, &QLineEdit::textChanged, this, [this](const QString& text)
    {
        focus_pending_ = false;
        library_->set_filter(text);
        refresh();
    });
    connect(input_, &QLineEdit::returnPressed, this, [this]
    {
        if (in_library_) library_->focus_first_match();
        else if (waiting_) focus_pending_ = true;
        else focus_first();
    });
    connect(&ready_, &QFutureWatcherBase::finished, this, &playlist_search::refresh);
}

void playlist_search::show_library(bool active)
{
    in_library_ = active;
    focus_pending_ = false;
    refresh();
}

void playlist_search::refresh()
{
    if (in_library_) return;
    const auto keyword = input_->text().trimmed().normalized(QString::NormalizationForm_C);
    auto* model = lists_->playlists();
    waiting_ = !keyword.isEmpty() && !model->prepare_filter(ready_);
    if (waiting_) return;
    model->filter(keyword);
    emit applied();
    if (std::exchange(focus_pending_, false) && !keyword.isEmpty() && input_->hasFocus()) focus_first();
}

void playlist_search::focus_first()
{
    for (int i = 0; i < lists_->topLevelItemCount(); ++i)
    {
        playlist_row* playlist_item = lists_->topLevelItem(i);
        const auto first = lists_->model()->index(0, 0, lists_->playlists()->index_of(playlist_item));
        if (first.isValid())
        {
            lists_->setCurrentIndex(first);
            lists_->setFocus();
            return;
        }
    }
}
