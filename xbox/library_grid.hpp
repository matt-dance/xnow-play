// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>

namespace libraryGrid {
constexpr unsigned columns=6,rows=2,capacity=columns*rows;
inline unsigned first(unsigned selected) {
    const auto row=selected/columns;
    return row<rows?0:(row+1-rows)*columns;
}
// Stop at row edges. Moving down into a short last row selects its closest tile.
inline unsigned move(unsigned selected,unsigned count,int dx,int dy) {
    if(selected>=count)return 0;
    const auto column=selected%columns;
    if(dy<0&&selected>=columns)return selected-columns;
    if(dy>0&&selected-column+columns<count)return std::min(selected+columns,count-1);
    if(dx<0&&column)return selected-1;
    if(dx>0&&column+1<columns&&selected+1<count)return selected+1;
    return selected;
}
}
