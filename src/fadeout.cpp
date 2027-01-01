#include "fadeout.hpp"

namespace hyprniri {
void setFadeoutRounding(Desktop::CWindowFadeout& fadeout, int rounding, float roundingPower) {
    fadeout.m_rounding = rounding;
    fadeout.m_roundingPower = roundingPower;
}
}
