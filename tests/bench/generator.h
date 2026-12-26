// Deterministic data for the benchmarks: the same seed always gives the same database.
#pragma once

#include <QByteArray>
#include <QString>

#include <random>

namespace tide::storage {
class Database;
}

namespace tide::bench {

class Generator {
public:
    explicit Generator(quint32 seed = 20261225) : random_(seed) {}

    // Folders two levels deep, tags, `feeds` feeds and `articles` articles spread over them:
    // bodies of 2 to 25 KB, 30% unread, 2% starred, 5% tagged. Throws on a storage error.
    void fill(storage::Database& db, int feeds, int articles);

    // An RSS document with `items` new items, with markup the sanitizer has to work on.
    QByteArray rssFeed(int serial, int items);

    static constexpr qint64 kNow = 1'798'000'000;
    static constexpr int kFolders = 20;

private:
    QString words(int bytes);
    int between(int low, int high);

    std::mt19937 random_;
};

}  // namespace tide::bench
