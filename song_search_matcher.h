#ifndef SONG_SEARCH_MATCHER_H
#define SONG_SEARCH_MATCHER_H

#include <QStringMatcher>
#include <algorithm>

class song_search_matcher
{
   public:
    explicit song_search_matcher(const QString& query) : matcher_(query, Qt::CaseInsensitive)
    {
        // Qt 6.9 的 QStringMatcher 在不区分大小写时会漏掉代理对。
        if (std::any_of(query.cbegin(), query.cend(), [](QChar ch) { return ch.isSurrogate(); }))
            surrogate_query_ = query;
        else if (query.size() >= 2 && query.size() <= 3)
            short_query_ = query;
    }

    bool matches(QStringView text) const
    {
        if (!surrogate_query_.isEmpty()) return text.contains(surrogate_query_, Qt::CaseInsensitive);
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
    QString surrogate_query_;
};

#endif
