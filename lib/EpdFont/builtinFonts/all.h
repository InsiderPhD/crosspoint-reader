#pragma once

#include <DevicePolicy.h>  // CROSSPOINT_BUILTIN_FONTS_4BIT

// Bookerly is the only built-in reader family (8/10/12/14 pt = Small .. X-Large). Every other
// reading family is an SD card font (docs/sd-card-fonts.md, lib/EpdFont/scripts/sd-fonts.yaml).
//
// A build links one of two renders of it: 2-bit glyphs, or the 4-bit ones under 4bit/ for a
// board that draws 16-level text from them (the Picco, see lib/DevicePolicy). Both define the
// same font objects, with the same metrics and kerning.
#if CROSSPOINT_BUILTIN_FONTS_4BIT
#include <builtinFonts/4bit/bookerly_8_bold.h>
#include <builtinFonts/4bit/bookerly_8_italic.h>
#include <builtinFonts/4bit/bookerly_8_regular.h>
#include <builtinFonts/4bit/bookerly_10_bold.h>
#include <builtinFonts/4bit/bookerly_10_italic.h>
#include <builtinFonts/4bit/bookerly_10_regular.h>
#include <builtinFonts/4bit/bookerly_12_bold.h>
#include <builtinFonts/4bit/bookerly_12_italic.h>
#include <builtinFonts/4bit/bookerly_12_regular.h>
#include <builtinFonts/4bit/bookerly_14_bold.h>
#include <builtinFonts/4bit/bookerly_14_italic.h>
#include <builtinFonts/4bit/bookerly_14_regular.h>
#else
#include <builtinFonts/bookerly_8_bold.h>
#include <builtinFonts/bookerly_8_italic.h>
#include <builtinFonts/bookerly_8_regular.h>
#include <builtinFonts/bookerly_10_bold.h>
#include <builtinFonts/bookerly_10_italic.h>
#include <builtinFonts/bookerly_10_regular.h>
#include <builtinFonts/bookerly_12_bold.h>
#include <builtinFonts/bookerly_12_italic.h>
#include <builtinFonts/bookerly_12_regular.h>
#include <builtinFonts/bookerly_14_bold.h>
#include <builtinFonts/bookerly_14_italic.h>
#include <builtinFonts/bookerly_14_regular.h>
#endif

// UI fonts: Ubuntu 10/12 (UI_10 / UI_12_FONT_ID) and NotoSans 8 regular (SMALL_FONT_ID).
#include <builtinFonts/notosans_8_regular.h>
#include <builtinFonts/ubuntu_10_bold.h>
#include <builtinFonts/ubuntu_10_regular.h>
#include <builtinFonts/ubuntu_12_bold.h>
#include <builtinFonts/ubuntu_12_regular.h>
// Ubuntu 14: the 12pt slot of a -DCROSSPOINT_UI_FONT_LARGE=1 build (the default, see [base]).
#include <builtinFonts/ubuntu_14_bold.h>
#include <builtinFonts/ubuntu_14_regular.h>
