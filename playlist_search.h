#ifndef PLAYLIST_SEARCH_H
#define PLAYLIST_SEARCH_H

#include <QFutureWatcher>

class music_library_view;
class playlist_view;
class QLineEdit;

class playlist_search final : public QObject
{
    Q_OBJECT

   public:
    playlist_search(QLineEdit* input, playlist_view* lists, music_library_view* library);
    void show_library(bool active);
    void refresh();

   signals:
    void applied();

   private:
    void focus_first();
    QLineEdit* input_;
    playlist_view* lists_;
    music_library_view* library_;
    QFutureWatcher<void> ready_;
    bool in_library_ = false;
    bool waiting_ = false;
    bool focus_pending_ = false;
};

#endif
