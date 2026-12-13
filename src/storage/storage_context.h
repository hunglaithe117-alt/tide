// What one submitted command sees: the live Database and the delta recorder for its batch
// (02 §4.1, 05 §3.1).
#pragma once

#include <QVector>

#include <utility>

namespace tide::storage {

class Database;

// The deltas of one submitted command. A command records what it changed and the engine emits
// at most one signal of each kind after the command's transaction has committed — never one
// per row (05 §3.1 patches the list model in place, so a batch of 200 inserts must arrive as a
// single articlesInserted()).
//
// Recording an id twice keeps it once: the model applies the same patch twice otherwise, which
// is a wasted dataChanged() and, for inserted rows, a duplicate insert. Batches are bounded by
// the 200-row transaction size of 02 §6.1, so the linear membership check is the cheap choice.
class CommandDeltas {
public:
    void inserted(const QVector<qint64>& articleIds) { appendUnique(&inserted_, articleIds); }
    void updated(const QVector<qint64>& articleIds) { appendUnique(&updated_, articleIds); }
    void removed(const QVector<qint64>& articleIds) { appendUnique(&removed_, articleIds); }
    void feedsChanged() { feedsChanged_ = true; }

    bool empty() const noexcept {
        return inserted_.isEmpty() && updated_.isEmpty() && removed_.isEmpty() && !feedsChanged_;
    }

    // Transfers a batch to the emitter. Only StorageThread calls these, once per command.
    QVector<qint64> takeInserted() { return std::exchange(inserted_, {}); }
    QVector<qint64> takeUpdated() { return std::exchange(updated_, {}); }
    QVector<qint64> takeRemoved() { return std::exchange(removed_, {}); }
    bool takeFeedsChanged() noexcept { return std::exchange(feedsChanged_, false); }

private:
    static void appendUnique(QVector<qint64>* target, const QVector<qint64>& ids) {
        for (const qint64 id : ids) {
            if (!target->contains(id)) {
                target->append(id);
            }
        }
    }

    QVector<qint64> inserted_;
    QVector<qint64> updated_;
    QVector<qint64> removed_;
    bool feedsChanged_ = false;
};

// The argument of every command body. `db` is the single connection that lives on the storage
// thread (ADR-004); `deltas` outlives the command and is drained by the engine.
struct StorageContext {
    Database& db;
    CommandDeltas& deltas;
};

}  // namespace tide::storage
