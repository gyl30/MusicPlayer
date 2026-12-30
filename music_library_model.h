#ifndef MUSIC_LIBRARY_MODEL_H
#define MUSIC_LIBRARY_MODEL_H

#include <QAbstractItemModel>
#include <QSet>
#include <optional>
#include <memory>
#include <unordered_map>
#include "playlist_data.h"

class track_store;
class track_search;

class music_library_model final : public QAbstractItemModel
{
   public:
    explicit music_library_model(QObject* parent, std::shared_ptr<track_store> store = {});
    enum class grouping { none, artist, album };

    int columnCount(const QModelIndex& = {}) const override { return 2; }
    int rowCount(const QModelIndex& parent = {}) const override;
    QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
    QModelIndex parent(const QModelIndex& index) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;

    void load(QList<LibrarySong> entries, grouping mode, bool review);
    bool update_memberships(const QList<LibrarySong>& entries);
    bool contains_path(const QString& path) const { return by_path_.find(path) != by_path_.end(); }
    void update_tags(const QMap<QString, scanned_song>& tags);
    void regroup(grouping mode);
    void filter(const QString& keyword);
    const QString& keyword() const { return filter_; }
    void set_playing_path(const QString& path);
    QModelIndex find_song(const QString& path) const;
    const QStringList& paths() const { return paths_; }
    const QSet<QString>& durations() const { return durations_; }

   private:
    struct details
    {
        QStringList playlists;
        QString search;
        mutable std::optional<bool> available;
        track_id id = -1;
        int parent_row = -1;
        int row = -1;
    };
    struct group
    {
        QString name;
        QList<qsizetype> members;
        QList<qsizetype> hits;
    };

    QStringView search_text(const details& item) const;
    void update_durations();
    void build_groups();
    void project();
    bool is_group(const QModelIndex& index) const;

    std::shared_ptr<track_store> store_;
    std::shared_ptr<const track_search> snapshot_;
    QList<Song> songs_;
    QList<details> details_;
    std::unordered_map<QString, qsizetype> by_path_;
    QList<qsizetype> order_;
    QList<group> groups_;
    QList<int> visible_groups_;
    QSet<QString> durations_;
    QStringList paths_;
    QString playing_path_;
    QString filter_;
    grouping mode_ = grouping::none;
    bool review_ = false;
};
#endif
