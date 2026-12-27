#pragma once

namespace hyprniri {
// The scrolling column owns the horizontal interval, including during swipes.
// Only the vertical bounds come from the monitor and its reserved panels.
template<class Box>
Box maximizedBox(Box column, const Box& available) {
    column.y = available.y;
    column.h = available.h;
    return column;
}
}
