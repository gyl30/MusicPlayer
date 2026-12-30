#ifndef SONG_SEARCH_MATCHER_H
#define SONG_SEARCH_MATCHER_H

#include <QStringMatcher>
#include <algorithm>

class song_search_matcher
{
   public:
    explicit song_search_matcher(const QString& query) : matcher_(query, Qt::CaseInsensitive)
    {
        if (query.size() >= 2 && query.size() <= 3 && std::none_of(query.cbegin(), query.cend(), [](QChar ch) { return ch.isSurrogate(); }))
            short_query_ = query;
    }

    bool matches(QStringView text) const
    {
        if (short_query_.isEmpty()) return matcher_.indexIn(text) >= 0;
        const auto last = short_query_.back();
        const auto offset = short_query_.size() - 1;
        const auto sensitivity = last.isDigit() ? Qt::CaseSensitive : Qt::CaseInsensitive;
        for (auto pos = text.indexOf(last, offset, sensitivity); pos >= 0; pos = text.indexOf(last, pos + 1, sensitivity))
            if (text.sliced(pos - offset).startsWith(short_query_, Qt::CaseInsensitive)) return true;
        return false;
    }

   private:
    QStringMatcher matcher_;
    QString short_query_;
};

#endif
