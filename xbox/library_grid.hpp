// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>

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

// OpenNOW Console Mode asymmetric 5-column grid (2 visible rows; optional 2x1 wide hero card at index 0).
namespace consoleGrid {
constexpr unsigned columns=5,visibleRows=2;
struct Cell { unsigned row=0,col=0,colSpan=1; };

inline Cell cellOf(unsigned index,bool featured) noexcept {
    if(!featured)return {index/columns,index%columns,1};
    if(index==0)return {0,0,2};
    if(index<columns-1)return {0,index+1,1};
    const unsigned rem=index-(columns-1);
    return {1+rem/columns,rem%columns,1};
}
inline unsigned rowStart(unsigned row,bool featured) noexcept {
    if(!featured||row==0)return row*columns;
    return (columns-1)+(row-1)*columns;
}
inline unsigned rowLength(unsigned row,unsigned count,bool featured) noexcept {
    const unsigned start=rowStart(row,featured);
    if(start>=count)return 0;
    const unsigned maxInRow=(featured&&row==0)?(columns-1):columns;
    return std::min(maxInRow,count-start);
}
inline unsigned totalRows(unsigned count,bool featured) noexcept {
    if(!count)return 0;
    return cellOf(count-1,featured).row+1;
}
inline unsigned firstRow(unsigned selected,bool featured) noexcept {
    const unsigned row=cellOf(selected,featured).row;
    return row<visibleRows?0:row+1-visibleRows;
}
inline unsigned indexAt(unsigned row,unsigned col,unsigned count,bool featured) noexcept {
    if(!count)return 0;
    const unsigned start=rowStart(row,featured);
    const unsigned len=rowLength(row,count,featured);
    if(!len)return count-1;
    if(featured&&row==0) {
        if(col<=1)return 0;
        const unsigned offset=col-1;
        return std::min(offset,len-1);
    }
    return start+std::min(col,len-1);
}
inline unsigned move(unsigned selected,unsigned count,int dx,int dy,bool featured) noexcept {
    if(!count)return 0;
    if(selected>=count)return 0;
    const auto cell=cellOf(selected,featured);
    if(dy<0&&cell.row>0)return indexAt(cell.row-1,cell.col,count,featured);
    if(dy>0&&cell.row+1<totalRows(count,featured))return indexAt(cell.row+1,cell.col,count,featured);
    const unsigned start=rowStart(cell.row,featured);
    const unsigned len=rowLength(cell.row,count,featured);
    if(dx<0&&selected>start)return selected-1;
    if(dx>0&&selected+1<start+len)return selected+1;
    return selected;
}
}

// 4x10 controller on-screen keyboard for Console Mode Search.
namespace consoleKeyboard {
constexpr unsigned rows=4,cols=10;
inline constexpr std::array<std::array<const char*,cols>,rows> keys={{
    {"1","2","3","4","5","6","7","8","9","0"},
    {"Q","W","E","R","T","Y","U","I","O","P"},
    {"A","S","D","F","G","H","J","K","L","DEL"},
    {"Z","X","C","V","B","N","M","SPC","CLR","GO"}
}};
inline const char* label(unsigned row,unsigned col) noexcept {
    return keys[row%rows][col%cols];
}
}
