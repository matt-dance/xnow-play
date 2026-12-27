// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "preferences.hpp"
#include <cmath>

namespace display {
struct Mode {
    unsigned width=0,height=0;
    double hz=0;
    bool hdrSupported=false,hdrActive=false;
    bool fast() const {return hz>=119&&hz<=121;} // includes 119.88
    bool uhd() const {return width>=3840&&height>=2160;}
};
inline void observe(opennow::Device& d,Mode m,bool current=false) {
    if(current) {
        d.outputWidth=m.width;d.outputHeight=m.height;
        d.outputHz=static_cast<unsigned>(std::round(m.hz));
        d.outputHdr=m.hdrActive;
    }
    d.display120|=m.fast();
    d.display4k|=m.uhd()&&m.hz>=59;
    d.display4k120|=m.uhd()&&m.fast();
    d.displayHdr|=m.hdrSupported;
}
// Keep the user's current output if it meets the target. Don't switch a 4K
// stream down to 1080p just because that's the only mode offering 120 Hz.
inline int rank(Mode m,int fps,int height,bool hdr=false) {
    if(!height||m.hz<59)return -1;
    if(hdr&&!m.hdrSupported)return -1;
    if(height>=2160) {
        if(!m.uhd())return -1;
        if(m.fast())return 4;
        return m.hz<=61?3:-1;
    }
    if(fps>60) {
        if(!m.fast())return -1;
        return m.uhd()?4:m.height>=1440?3:m.height>=1080?2:1;
    }
    if(!hdr||m.hz>61)return -1;
    return m.uhd()?4:m.height>=1440?3:m.height>=1080?2:1;
}
}
