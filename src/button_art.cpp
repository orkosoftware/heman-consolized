#include "button_art.h"
#include "glyphs.h"
#include "glyphs_alt.h"

namespace glyphs {
const unsigned char* round(int style, int b) { return style == 1 ? PS_DATA[b] : style == 2 ? SW_DATA[b] : DATA[b]; }
const unsigned char* pill(int style, int b) { return style == 1 ? PS_PILL[b] : style == 2 ? SW_PILL[b] : PILL[b]; }
}
