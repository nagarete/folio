#pragma once

#include <QList>
#include <QString>

// Where an item on disk went, for its star to follow.
struct ItemMove {
    enum Kind {
        // The item itself, with everything in it.
        Whole,
        // A folder emptied into the one already at `to`, and removed: what
        // was in it is told of on its own.
        Merged,
        // The other way: the folder at `to`, which had gone into the one at
        // `from`, is there again. The one at `from` stays.
        Unmerged,
    };
    Kind kind = Whole;
    QString from, to;
};
using ItemMoves = QList<ItemMove>;
