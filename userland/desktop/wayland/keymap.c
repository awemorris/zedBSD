/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keyboard's XKB keymap (ws035-p078): layouts (US, US International,
 * French, Spanish, German) that toolkits compile with libxkbcommon to turn
 * the evdev key codes the compositor sends into characters.
 *
 * The keymap is complete in itself (no include statements), as the
 * wl_keyboard.keymap format xkb_v1 asks.  Its key codes are the evdev codes
 * plus 8; its real modifiers are in the standard order, so the masks
 * the compositor sends in wl_keyboard.modifiers (Shift 0x1, Lock 0x2, Control
 * 0x4, Mod1 = Alt 0x8, Mod2 = NumLock 0x10, Mod4 = Super 0x40, Mod5 = AltGr
 * 0x80) mean the same to the client.
 */

#include "keymap.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char keymap_header[] =
	"xkb_keymap {\n"
	"xkb_keycodes \"evdev\" {\n"
	"\tminimum = 8;\n"
	"\tmaximum = 255;\n"
	"\t<ESC> = 9; <AE01> = 10; <AE02> = 11; <AE03> = 12; <AE04> = 13; <AE05> = 14;\n"
	"\t<AE06> = 15; <AE07> = 16; <AE08> = 17; <AE09> = 18; <AE10> = 19; <AE11> = 20;\n"
	"\t<AE12> = 21; <BKSP> = 22; <TAB> = 23;\n"
	"\t<AD01> = 24; <AD02> = 25; <AD03> = 26; <AD04> = 27; <AD05> = 28; <AD06> = 29;\n"
	"\t<AD07> = 30; <AD08> = 31; <AD09> = 32; <AD10> = 33; <AD11> = 34; <AD12> = 35;\n"
	"\t<RTRN> = 36; <LCTL> = 37;\n"
	"\t<AC01> = 38; <AC02> = 39; <AC03> = 40; <AC04> = 41; <AC05> = 42; <AC06> = 43;\n"
	"\t<AC07> = 44; <AC08> = 45; <AC09> = 46; <AC10> = 47; <AC11> = 48; <TLDE> = 49;\n"
	"\t<LFSH> = 50; <BKSL> = 51;\n"
	"\t<AB01> = 52; <AB02> = 53; <AB03> = 54; <AB04> = 55; <AB05> = 56; <AB06> = 57;\n"
	"\t<AB07> = 58; <AB08> = 59; <AB09> = 60; <AB10> = 61; <RTSH> = 62;\n"
	"\t<KPMU> = 63; <LALT> = 64; <SPCE> = 65; <CAPS> = 66;\n"
	"\t<FK01> = 67; <FK02> = 68; <FK03> = 69; <FK04> = 70; <FK05> = 71; <FK06> = 72;\n"
	"\t<FK07> = 73; <FK08> = 74; <FK09> = 75; <FK10> = 76; <NMLK> = 77; <SCLK> = 78;\n"
	"\t<KP7> = 79; <KP8> = 80; <KP9> = 81; <KPSU> = 82; <KP4> = 83; <KP5> = 84;\n"
	"\t<KP6> = 85; <KPAD> = 86; <KP1> = 87; <KP2> = 88; <KP3> = 89; <KP0> = 90;\n"
	"\t<KPDL> = 91; <LSGT> = 94; <FK11> = 95; <FK12> = 96; <KPEN> = 104;\n"
	"\t<RCTL> = 105; <KPDV> = 106; <PRSC> = 107; <RALT> = 108; <HOME> = 110;\n"
	"\t<UP> = 111; <PGUP> = 112; <LEFT> = 113; <RGHT> = 114; <END> = 115;\n"
	"\t<DOWN> = 116; <PGDN> = 117; <INS> = 118; <DELE> = 119; <PAUS> = 127;\n"
	"\t<LWIN> = 133; <RWIN> = 134; <COMP> = 135;\n"
	"\t<AE13> = 132; <AB11> = 97; <HENK> = 100; <HKTG> = 101; <MUHE> = 102;\n"
	"\tindicator 1 = \"Caps Lock\";\n"
	"\tindicator 2 = \"Num Lock\";\n"
	"};\n"
	"xkb_types \"basic\" {\n"
	"\tvirtual_modifiers NumLock,Alt,Super,LevelThree;\n"
	"\ttype \"ONE_LEVEL\" {\n"
	"\t\tmodifiers = none;\n"
	"\t\tlevel_name[Level1] = \"Any\";\n"
	"\t};\n"
	"\ttype \"TWO_LEVEL\" {\n"
	"\t\tmodifiers = Shift;\n"
	"\t\tmap[Shift] = Level2;\n"
	"\t\tlevel_name[Level1] = \"Base\";\n"
	"\t\tlevel_name[Level2] = \"Shift\";\n"
	"\t};\n"
	"\ttype \"ALPHABETIC\" {\n"
	"\t\tmodifiers = Shift+Lock;\n"
	"\t\tmap[Shift] = Level2;\n"
	"\t\tmap[Lock] = Level2;\n"
	"\t\tlevel_name[Level1] = \"Base\";\n"
	"\t\tlevel_name[Level2] = \"Caps\";\n"
	"\t};\n"
	"\ttype \"THREE_LEVEL\" {\n"
	"\t\tmodifiers = Shift+LevelThree;\n"
	"\t\tmap[Shift] = Level2;\n"
	"\t\tmap[LevelThree] = Level3;\n"
	"\t\tlevel_name[Level1] = \"Base\";\n"
	"\t\tlevel_name[Level2] = \"Shift\";\n"
	"\t\tlevel_name[Level3] = \"Alt Base\";\n"
	"\t};\n"
	"\ttype \"FOUR_LEVEL\" {\n"
	"\t\tmodifiers = Shift+LevelThree;\n"
	"\t\tmap[Shift] = Level2;\n"
	"\t\tmap[LevelThree] = Level3;\n"
	"\t\tmap[Shift+LevelThree] = Level4;\n"
	"\t\tlevel_name[Level1] = \"Base\";\n"
	"\t\tlevel_name[Level2] = \"Shift\";\n"
	"\t\tlevel_name[Level3] = \"Alt Base\";\n"
	"\t\tlevel_name[Level4] = \"Shift Alt\";\n"
	"\t};\n"
	"\ttype \"FOUR_LEVEL_ALPHABETIC\" {\n"
	"\t\tmodifiers = Shift+Lock+LevelThree;\n"
	"\t\tmap[Shift] = Level2;\n"
	"\t\tmap[Lock] = Level2;\n"
	"\t\tmap[LevelThree] = Level3;\n"
	"\t\tmap[Shift+LevelThree] = Level4;\n"
	"\t\tmap[Lock+LevelThree] = Level4;\n"
	"\t\tmap[Shift+Lock+LevelThree] = Level3;\n"
	"\t\tlevel_name[Level1] = \"Base\";\n"
	"\t\tlevel_name[Level2] = \"Caps\";\n"
	"\t\tlevel_name[Level3] = \"Alt Base\";\n"
	"\t\tlevel_name[Level4] = \"Shift Alt\";\n"
	"\t};\n"
	"\ttype \"KEYPAD\" {\n"
	"\t\tmodifiers = Shift+NumLock;\n"
	"\t\tmap[None] = Level1;\n"
	"\t\tmap[Shift] = Level2;\n"
	"\t\tmap[NumLock] = Level2;\n"
	"\t\tmap[Shift+NumLock] = Level1;\n"
	"\t\tlevel_name[Level1] = \"Base\";\n"
	"\t\tlevel_name[Level2] = \"Number\";\n"
	"\t};\n"
	"};\n"
	"xkb_compatibility \"basic\" {\n"
	"\tvirtual_modifiers NumLock,Alt,Super,LevelThree;\n"
	"\tinterpret.useModMapMods = AnyLevel;\n"
	"\tinterpret.repeat = False;\n"
	"\tinterpret Shift_L+AnyOfOrNone(all) { action = SetMods(modifiers=Shift,clearLocks); };\n"
	"\tinterpret Shift_R+AnyOfOrNone(all) { action = SetMods(modifiers=Shift,clearLocks); };\n"
	"\tinterpret Control_L+AnyOfOrNone(all) { action = SetMods(modifiers=Control,clearLocks); };\n"
	"\tinterpret Control_R+AnyOfOrNone(all) { action = SetMods(modifiers=Control,clearLocks); };\n"
	"\tinterpret Alt_L+AnyOfOrNone(all) { virtualModifier = Alt; action = SetMods(modifiers=modMapMods,clearLocks); };\n"
	"\tinterpret Alt_R+AnyOfOrNone(all) { virtualModifier = Alt; action = SetMods(modifiers=modMapMods,clearLocks); };\n"
	"\tinterpret ISO_Level3_Shift+AnyOfOrNone(all) { virtualModifier = LevelThree; action = SetMods(modifiers=modMapMods,clearLocks); };\n"
	"\tinterpret Super_L+AnyOfOrNone(all) { virtualModifier = Super; action = SetMods(modifiers=modMapMods,clearLocks); };\n"
	"\tinterpret Super_R+AnyOfOrNone(all) { virtualModifier = Super; action = SetMods(modifiers=modMapMods,clearLocks); };\n"
	"\tinterpret Caps_Lock+AnyOfOrNone(all) { action = LockMods(modifiers=Lock); };\n"
	"\tinterpret Num_Lock+AnyOf(all) { virtualModifier = NumLock; action = LockMods(modifiers=NumLock); };\n"
	"\tinterpret Any+Exactly(Lock) { action = LockMods(modifiers=Lock); };\n"
	"\tindicator \"Caps Lock\" { whichModState = locked; modifiers = Lock; };\n"
	"\tindicator \"Num Lock\" { whichModState = locked; modifiers = NumLock; };\n"
	"};\n";

static const char keymap_common_tail[] =
	"\tkey <ESC> { [ Escape ] };\n"
	"\tkey <BKSP> { [ BackSpace ] };\n"
	"\tkey <TAB> { [ Tab, ISO_Left_Tab ] };\n"
	"\tkey <RTRN> { [ Return ] };\n"
	"\tkey <LCTL> { [ Control_L ] };\n"
	"\tkey <LFSH> { [ Shift_L ] };\n"
	"\tkey <RTSH> { [ Shift_R ] };\n"
	"\tkey <KPMU> { [ KP_Multiply ] };\n"
	"\tkey <LALT> { [ Alt_L, Meta_L ] };\n"
	"\tkey <SPCE> { [ space ] };\n"
	"\tkey <CAPS> { [ Caps_Lock ] };\n"
	"\tkey <FK01> { [ F1 ] };\n"
	"\tkey <FK02> { [ F2 ] };\n"
	"\tkey <FK03> { [ F3 ] };\n"
	"\tkey <FK04> { [ F4 ] };\n"
	"\tkey <FK05> { [ F5 ] };\n"
	"\tkey <FK06> { [ F6 ] };\n"
	"\tkey <FK07> { [ F7 ] };\n"
	"\tkey <FK08> { [ F8 ] };\n"
	"\tkey <FK09> { [ F9 ] };\n"
	"\tkey <FK10> { [ F10 ] };\n"
	"\tkey <FK11> { [ F11 ] };\n"
	"\tkey <FK12> { [ F12 ] };\n"
	"\tkey <NMLK> { [ Num_Lock ] };\n"
	"\tkey <SCLK> { [ Scroll_Lock ] };\n"
	"\tkey <KP7> { [ KP_Home, KP_7 ] };\n"
	"\tkey <KP8> { [ KP_Up, KP_8 ] };\n"
	"\tkey <KP9> { [ KP_Prior, KP_9 ] };\n"
	"\tkey <KPSU> { [ KP_Subtract ] };\n"
	"\tkey <KP4> { [ KP_Left, KP_4 ] };\n"
	"\tkey <KP5> { [ KP_Begin, KP_5 ] };\n"
	"\tkey <KP6> { [ KP_Right, KP_6 ] };\n"
	"\tkey <KPAD> { [ KP_Add ] };\n"
	"\tkey <KP1> { [ KP_End, KP_1 ] };\n"
	"\tkey <KP2> { [ KP_Down, KP_2 ] };\n"
	"\tkey <KP3> { [ KP_Next, KP_3 ] };\n"
	"\tkey <KP0> { [ KP_Insert, KP_0 ] };\n"
	"\tkey <KPDL> { [ KP_Delete, KP_Decimal ] };\n"
	"\tkey <KPEN> { [ KP_Enter ] };\n"
	"\tkey <RCTL> { [ Control_R ] };\n"
	"\tkey <KPDV> { [ KP_Divide ] };\n"
	"\tkey <PRSC> { [ Print ] };\n"
	"\tkey <HOME> { [ Home ] };\n"
	"\tkey <UP> { [ Up ] };\n"
	"\tkey <PGUP> { [ Prior ] };\n"
	"\tkey <LEFT> { [ Left ] };\n"
	"\tkey <RGHT> { [ Right ] };\n"
	"\tkey <END> { [ End ] };\n"
	"\tkey <DOWN> { [ Down ] };\n"
	"\tkey <PGDN> { [ Next ] };\n"
	"\tkey <INS> { [ Insert ] };\n"
	"\tkey <DELE> { [ Delete ] };\n"
	"\tkey <PAUS> { [ Pause ] };\n"
	"\tkey <LWIN> { [ Super_L ] };\n"
	"\tkey <RWIN> { [ Super_R ] };\n"
	"\tkey <COMP> { [ Menu ] };\n"
	"\tmodifier_map Shift { <LFSH>, <RTSH> };\n"
	"\tmodifier_map Lock { <CAPS> };\n"
	"\tmodifier_map Control { <LCTL>, <RCTL> };\n"
	"\tmodifier_map Mod2 { <NMLK> };\n"
	"\tmodifier_map Mod4 { <LWIN>, <RWIN> };\n";

static const char keymap_symbols_us[] =
	"xkb_symbols \"us\" {\n"
	"\tname[group1] = \"English (US)\";\n"
	"\tkey <AE01> { [ 1, exclam ] };\n"
	"\tkey <AE02> { [ 2, at ] };\n"
	"\tkey <AE03> { [ 3, numbersign ] };\n"
	"\tkey <AE04> { [ 4, dollar ] };\n"
	"\tkey <AE05> { [ 5, percent ] };\n"
	"\tkey <AE06> { [ 6, asciicircum ] };\n"
	"\tkey <AE07> { [ 7, ampersand ] };\n"
	"\tkey <AE08> { [ 8, asterisk ] };\n"
	"\tkey <AE09> { [ 9, parenleft ] };\n"
	"\tkey <AE10> { [ 0, parenright ] };\n"
	"\tkey <AE11> { [ minus, underscore ] };\n"
	"\tkey <AE12> { [ equal, plus ] };\n"
	"\tkey <AD01> { [ q, Q ] };\n"
	"\tkey <AD02> { [ w, W ] };\n"
	"\tkey <AD03> { [ e, E ] };\n"
	"\tkey <AD04> { [ r, R ] };\n"
	"\tkey <AD05> { [ t, T ] };\n"
	"\tkey <AD06> { [ y, Y ] };\n"
	"\tkey <AD07> { [ u, U ] };\n"
	"\tkey <AD08> { [ i, I ] };\n"
	"\tkey <AD09> { [ o, O ] };\n"
	"\tkey <AD10> { [ p, P ] };\n"
	"\tkey <AD11> { [ bracketleft, braceleft ] };\n"
	"\tkey <AD12> { [ bracketright, braceright ] };\n"
	"\tkey <AC01> { [ a, A ] };\n"
	"\tkey <AC02> { [ s, S ] };\n"
	"\tkey <AC03> { [ d, D ] };\n"
	"\tkey <AC04> { [ f, F ] };\n"
	"\tkey <AC05> { [ g, G ] };\n"
	"\tkey <AC06> { [ h, H ] };\n"
	"\tkey <AC07> { [ j, J ] };\n"
	"\tkey <AC08> { [ k, K ] };\n"
	"\tkey <AC09> { [ l, L ] };\n"
	"\tkey <AC10> { [ semicolon, colon ] };\n"
	"\tkey <AC11> { [ apostrophe, quotedbl ] };\n"
	"\tkey <TLDE> { [ grave, asciitilde ] };\n"
	"\tkey <BKSL> { [ backslash, bar ] };\n"
	"\tkey <AB01> { [ z, Z ] };\n"
	"\tkey <AB02> { [ x, X ] };\n"
	"\tkey <AB03> { [ c, C ] };\n"
	"\tkey <AB04> { [ v, V ] };\n"
	"\tkey <AB05> { [ b, B ] };\n"
	"\tkey <AB06> { [ n, N ] };\n"
	"\tkey <AB07> { [ m, M ] };\n"
	"\tkey <AB08> { [ comma, less ] };\n"
	"\tkey <AB09> { [ period, greater ] };\n"
	"\tkey <AB10> { [ slash, question ] };\n"
	"\tkey <LSGT> { [ less, greater ] };\n"
	"\tkey <RALT> { [ Alt_R, Meta_R ] };\n"
	"\tmodifier_map Mod1 { <LALT>, <RALT> };\n";

static const char keymap_symbols_us_intl[] =
	"xkb_symbols \"us-intl\" {\n"
	"\tname[group1] = \"English (US, International)\";\n"
	"\tkey <AE01> { type[group1] = \"FOUR_LEVEL\", [ 1, exclam, exclamdown, onesuperior ] };\n"
	"\tkey <AE02> { type[group1] = \"FOUR_LEVEL\", [ 2, at, twosuperior, NoSymbol ] };\n"
	"\tkey <AE03> { type[group1] = \"FOUR_LEVEL\", [ 3, numbersign, threesuperior, NoSymbol ] };\n"
	"\tkey <AE04> { type[group1] = \"FOUR_LEVEL\", [ 4, dollar, currency, sterling ] };\n"
	"\tkey <AE05> { type[group1] = \"FOUR_LEVEL\", [ 5, percent, EuroSign, NoSymbol ] };\n"
	"\tkey <AE06> { type[group1] = \"FOUR_LEVEL\", [ 6, dead_circumflex, onequarter, asciicircum ] };\n"
	"\tkey <AE07> { type[group1] = \"FOUR_LEVEL\", [ 7, ampersand, onehalf, NoSymbol ] };\n"
	"\tkey <AE08> { type[group1] = \"FOUR_LEVEL\", [ 8, asterisk, threequarters, NoSymbol ] };\n"
	"\tkey <AE09> { type[group1] = \"FOUR_LEVEL\", [ 9, parenleft, leftsinglequotemark, NoSymbol ] };\n"
	"\tkey <AE10> { type[group1] = \"FOUR_LEVEL\", [ 0, parenright, rightsinglequotemark, NoSymbol ] };\n"
	"\tkey <AE11> { type[group1] = \"FOUR_LEVEL\", [ minus, underscore, yen, NoSymbol ] };\n"
	"\tkey <AE12> { type[group1] = \"FOUR_LEVEL\", [ equal, plus, multiply, division ] };\n"
	"\tkey <AD01> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ q, Q, adiaeresis, Adiaeresis ] };\n"
	"\tkey <AD02> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ w, W, aring, Aring ] };\n"
	"\tkey <AD03> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ e, E, eacute, Eacute ] };\n"
	"\tkey <AD04> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ r, R, registered, NoSymbol ] };\n"
	"\tkey <AD05> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ t, T, thorn, THORN ] };\n"
	"\tkey <AD06> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ y, Y, udiaeresis, Udiaeresis ] };\n"
	"\tkey <AD07> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ u, U, uacute, Uacute ] };\n"
	"\tkey <AD08> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ i, I, iacute, Iacute ] };\n"
	"\tkey <AD09> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ o, O, oacute, Oacute ] };\n"
	"\tkey <AD10> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ p, P, odiaeresis, Odiaeresis ] };\n"
	"\tkey <AD11> { type[group1] = \"FOUR_LEVEL\", [ bracketleft, braceleft, guillemotleft, NoSymbol ] };\n"
	"\tkey <AD12> { type[group1] = \"FOUR_LEVEL\", [ bracketright, braceright, guillemotright, NoSymbol ] };\n"
	"\tkey <AC01> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ a, A, aacute, Aacute ] };\n"
	"\tkey <AC02> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ s, S, ssharp, section ] };\n"
	"\tkey <AC03> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ d, D, eth, ETH ] };\n"
	"\tkey <AC04> { [ f, F ] };\n"
	"\tkey <AC05> { [ g, G ] };\n"
	"\tkey <AC06> { [ h, H ] };\n"
	"\tkey <AC07> { [ j, J ] };\n"
	"\tkey <AC08> { [ k, K ] };\n"
	"\tkey <AC09> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ l, L, oslash, Ooblique ] };\n"
	"\tkey <AC10> { type[group1] = \"FOUR_LEVEL\", [ semicolon, colon, paragraph, degree ] };\n"
	"\tkey <AC11> { type[group1] = \"FOUR_LEVEL\", [ dead_acute, dead_diaeresis, apostrophe, quotedbl ] };\n"
	"\tkey <TLDE> { type[group1] = \"FOUR_LEVEL\", [ dead_grave, dead_tilde, grave, asciitilde ] };\n"
	"\tkey <BKSL> { type[group1] = \"FOUR_LEVEL\", [ backslash, bar, notsign, brokenbar ] };\n"
	"\tkey <AB01> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ z, Z, ae, AE ] };\n"
	"\tkey <AB02> { [ x, X ] };\n"
	"\tkey <AB03> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ c, C, copyright, cent ] };\n"
	"\tkey <AB04> { [ v, V ] };\n"
	"\tkey <AB05> { [ b, B ] };\n"
	"\tkey <AB06> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ n, N, ntilde, Ntilde ] };\n"
	"\tkey <AB07> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ m, M, mu, NoSymbol ] };\n"
	"\tkey <AB08> { type[group1] = \"FOUR_LEVEL\", [ comma, less, ccedilla, Ccedilla ] };\n"
	"\tkey <AB09> { [ period, greater ] };\n"
	"\tkey <AB10> { type[group1] = \"FOUR_LEVEL\", [ slash, question, questiondown, NoSymbol ] };\n"
	"\tkey <LSGT> { type[group1] = \"FOUR_LEVEL\", [ less, greater, backslash, bar ] };\n"
	"\tkey <RALT> { [ ISO_Level3_Shift ] };\n"
	"\tmodifier_map Mod1 { <LALT> };\n"
	"\tmodifier_map Mod5 { <RALT> };\n";

static const char keymap_symbols_fr[] =
	"xkb_symbols \"fr\" {\n"
	"\tname[group1] = \"French\";\n"
	"\tkey <AE01> { type[group1] = \"FOUR_LEVEL\", [ ampersand, 1, onesuperior, NoSymbol ] };\n"
	"\tkey <AE02> { type[group1] = \"FOUR_LEVEL\", [ eacute, 2, asciitilde, Eacute ] };\n"
	"\tkey <AE03> { type[group1] = \"FOUR_LEVEL\", [ quotedbl, 3, numbersign, NoSymbol ] };\n"
	"\tkey <AE04> { type[group1] = \"FOUR_LEVEL\", [ apostrophe, 4, braceleft, NoSymbol ] };\n"
	"\tkey <AE05> { type[group1] = \"FOUR_LEVEL\", [ parenleft, 5, bracketleft, NoSymbol ] };\n"
	"\tkey <AE06> { type[group1] = \"FOUR_LEVEL\", [ minus, 6, bar, NoSymbol ] };\n"
	"\tkey <AE07> { type[group1] = \"FOUR_LEVEL\", [ egrave, 7, grave, Egrave ] };\n"
	"\tkey <AE08> { type[group1] = \"FOUR_LEVEL\", [ underscore, 8, backslash, NoSymbol ] };\n"
	"\tkey <AE09> { type[group1] = \"FOUR_LEVEL\", [ ccedilla, 9, asciicircum, Ccedilla ] };\n"
	"\tkey <AE10> { type[group1] = \"FOUR_LEVEL\", [ agrave, 0, at, Agrave ] };\n"
	"\tkey <AE11> { type[group1] = \"FOUR_LEVEL\", [ parenright, degree, bracketright, NoSymbol ] };\n"
	"\tkey <AE12> { type[group1] = \"FOUR_LEVEL\", [ equal, plus, braceright, NoSymbol ] };\n"
	"\tkey <AD01> { [ a, A ] };\n"
	"\tkey <AD02> { [ z, Z ] };\n"
	"\tkey <AD03> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ e, E, EuroSign, NoSymbol ] };\n"
	"\tkey <AD04> { [ r, R ] };\n"
	"\tkey <AD05> { [ t, T ] };\n"
	"\tkey <AD06> { [ y, Y ] };\n"
	"\tkey <AD07> { [ u, U ] };\n"
	"\tkey <AD08> { [ i, I ] };\n"
	"\tkey <AD09> { [ o, O ] };\n"
	"\tkey <AD10> { [ p, P ] };\n"
	"\tkey <AD11> { [ dead_circumflex, dead_diaeresis ] };\n"
	"\tkey <AD12> { type[group1] = \"FOUR_LEVEL\", [ dollar, sterling, currency, NoSymbol ] };\n"
	"\tkey <AC01> { [ q, Q ] };\n"
	"\tkey <AC02> { [ s, S ] };\n"
	"\tkey <AC03> { [ d, D ] };\n"
	"\tkey <AC04> { [ f, F ] };\n"
	"\tkey <AC05> { [ g, G ] };\n"
	"\tkey <AC06> { [ h, H ] };\n"
	"\tkey <AC07> { [ j, J ] };\n"
	"\tkey <AC08> { [ k, K ] };\n"
	"\tkey <AC09> { [ l, L ] };\n"
	"\tkey <AC10> { [ m, M ] };\n"
	"\tkey <AC11> { type[group1] = \"FOUR_LEVEL\", [ ugrave, percent, Ugrave, NoSymbol ] };\n"
	"\tkey <TLDE> { [ twosuperior, asciitilde ] };\n"
	"\tkey <BKSL> { [ asterisk, mu ] };\n"
	"\tkey <AB01> { [ w, W ] };\n"
	"\tkey <AB02> { [ x, X ] };\n"
	"\tkey <AB03> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ c, C, copyright, NoSymbol ] };\n"
	"\tkey <AB04> { [ v, V ] };\n"
	"\tkey <AB05> { [ b, B ] };\n"
	"\tkey <AB06> { [ n, N ] };\n"
	"\tkey <AB07> { [ comma, question ] };\n"
	"\tkey <AB08> { [ semicolon, period ] };\n"
	"\tkey <AB09> { [ colon, slash ] };\n"
	"\tkey <AB10> { [ exclam, section ] };\n"
	"\tkey <LSGT> { [ less, greater ] };\n"
	"\tkey <RALT> { [ ISO_Level3_Shift ] };\n"
	"\tmodifier_map Mod1 { <LALT> };\n"
	"\tmodifier_map Mod5 { <RALT> };\n";

static const char keymap_symbols_es[] =
	"xkb_symbols \"es\" {\n"
	"\tname[group1] = \"Spanish\";\n"
	"\tkey <AE01> { type[group1] = \"FOUR_LEVEL\", [ 1, exclam, bar, NoSymbol ] };\n"
	"\tkey <AE02> { type[group1] = \"FOUR_LEVEL\", [ 2, quotedbl, at, NoSymbol ] };\n"
	"\tkey <AE03> { type[group1] = \"FOUR_LEVEL\", [ 3, periodcentered, numbersign, NoSymbol ] };\n"
	"\tkey <AE04> { type[group1] = \"FOUR_LEVEL\", [ 4, dollar, asciitilde, NoSymbol ] };\n"
	"\tkey <AE05> { type[group1] = \"FOUR_LEVEL\", [ 5, percent, EuroSign, NoSymbol ] };\n"
	"\tkey <AE06> { type[group1] = \"FOUR_LEVEL\", [ 6, ampersand, notsign, NoSymbol ] };\n"
	"\tkey <AE07> { [ 7, slash ] };\n"
	"\tkey <AE08> { [ 8, parenleft ] };\n"
	"\tkey <AE09> { [ 9, parenright ] };\n"
	"\tkey <AE10> { [ 0, equal ] };\n"
	"\tkey <AE11> { [ apostrophe, question ] };\n"
	"\tkey <AE12> { [ exclamdown, questiondown ] };\n"
	"\tkey <AD01> { [ q, Q ] };\n"
	"\tkey <AD02> { [ w, W ] };\n"
	"\tkey <AD03> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ e, E, EuroSign, NoSymbol ] };\n"
	"\tkey <AD04> { [ r, R ] };\n"
	"\tkey <AD05> { [ t, T ] };\n"
	"\tkey <AD06> { [ y, Y ] };\n"
	"\tkey <AD07> { [ u, U ] };\n"
	"\tkey <AD08> { [ i, I ] };\n"
	"\tkey <AD09> { [ o, O ] };\n"
	"\tkey <AD10> { [ p, P ] };\n"
	"\tkey <AD11> { type[group1] = \"FOUR_LEVEL\", [ dead_grave, dead_circumflex, bracketleft, NoSymbol ] };\n"
	"\tkey <AD12> { type[group1] = \"FOUR_LEVEL\", [ plus, asterisk, bracketright, NoSymbol ] };\n"
	"\tkey <AC01> { [ a, A ] };\n"
	"\tkey <AC02> { [ s, S ] };\n"
	"\tkey <AC03> { [ d, D ] };\n"
	"\tkey <AC04> { [ f, F ] };\n"
	"\tkey <AC05> { [ g, G ] };\n"
	"\tkey <AC06> { [ h, H ] };\n"
	"\tkey <AC07> { [ j, J ] };\n"
	"\tkey <AC08> { [ k, K ] };\n"
	"\tkey <AC09> { [ l, L ] };\n"
	"\tkey <AC10> { [ ntilde, Ntilde ] };\n"
	"\tkey <AC11> { type[group1] = \"FOUR_LEVEL\", [ dead_acute, dead_diaeresis, braceleft, NoSymbol ] };\n"
	"\tkey <TLDE> { type[group1] = \"FOUR_LEVEL\", [ masculine, ordfeminine, backslash, NoSymbol ] };\n"
	"\tkey <BKSL> { type[group1] = \"FOUR_LEVEL\", [ ccedilla, Ccedilla, braceright, NoSymbol ] };\n"
	"\tkey <AB01> { [ z, Z ] };\n"
	"\tkey <AB02> { [ x, X ] };\n"
	"\tkey <AB03> { [ c, C ] };\n"
	"\tkey <AB04> { [ v, V ] };\n"
	"\tkey <AB05> { [ b, B ] };\n"
	"\tkey <AB06> { [ n, N ] };\n"
	"\tkey <AB07> { [ m, M ] };\n"
	"\tkey <AB08> { [ comma, semicolon ] };\n"
	"\tkey <AB09> { [ period, colon ] };\n"
	"\tkey <AB10> { [ minus, underscore ] };\n"
	"\tkey <LSGT> { [ less, greater ] };\n"
	"\tkey <RALT> { [ ISO_Level3_Shift ] };\n"
	"\tmodifier_map Mod1 { <LALT> };\n"
	"\tmodifier_map Mod5 { <RALT> };\n";

static const char keymap_symbols_de[] =
	"xkb_symbols \"de\" {\n"
	"\tname[group1] = \"German\";\n"
	"\tkey <AE01> { [ 1, exclam ] };\n"
	"\tkey <AE02> { type[group1] = \"FOUR_LEVEL\", [ 2, quotedbl, twosuperior, NoSymbol ] };\n"
	"\tkey <AE03> { type[group1] = \"FOUR_LEVEL\", [ 3, section, threesuperior, NoSymbol ] };\n"
	"\tkey <AE04> { [ 4, dollar ] };\n"
	"\tkey <AE05> { [ 5, percent ] };\n"
	"\tkey <AE06> { [ 6, ampersand ] };\n"
	"\tkey <AE07> { type[group1] = \"FOUR_LEVEL\", [ 7, slash, braceleft, NoSymbol ] };\n"
	"\tkey <AE08> { type[group1] = \"FOUR_LEVEL\", [ 8, parenleft, bracketleft, NoSymbol ] };\n"
	"\tkey <AE09> { type[group1] = \"FOUR_LEVEL\", [ 9, parenright, bracketright, NoSymbol ] };\n"
	"\tkey <AE10> { type[group1] = \"FOUR_LEVEL\", [ 0, equal, braceright, NoSymbol ] };\n"
	"\tkey <AE11> { type[group1] = \"FOUR_LEVEL\", [ ssharp, question, backslash, NoSymbol ] };\n"
	"\tkey <AE12> { [ dead_acute, dead_grave ] };\n"
	"\tkey <AD01> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ q, Q, at, NoSymbol ] };\n"
	"\tkey <AD02> { [ w, W ] };\n"
	"\tkey <AD03> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ e, E, EuroSign, NoSymbol ] };\n"
	"\tkey <AD04> { [ r, R ] };\n"
	"\tkey <AD05> { [ t, T ] };\n"
	"\tkey <AD06> { [ z, Z ] };\n"
	"\tkey <AD07> { [ u, U ] };\n"
	"\tkey <AD08> { [ i, I ] };\n"
	"\tkey <AD09> { [ o, O ] };\n"
	"\tkey <AD10> { [ p, P ] };\n"
	"\tkey <AD11> { [ udiaeresis, Udiaeresis ] };\n"
	"\tkey <AD12> { type[group1] = \"FOUR_LEVEL\", [ plus, asterisk, asciitilde, NoSymbol ] };\n"
	"\tkey <AC01> { [ a, A ] };\n"
	"\tkey <AC02> { [ s, S ] };\n"
	"\tkey <AC03> { [ d, D ] };\n"
	"\tkey <AC04> { [ f, F ] };\n"
	"\tkey <AC05> { [ g, G ] };\n"
	"\tkey <AC06> { [ h, H ] };\n"
	"\tkey <AC07> { [ j, J ] };\n"
	"\tkey <AC08> { [ k, K ] };\n"
	"\tkey <AC09> { [ l, L ] };\n"
	"\tkey <AC10> { [ odiaeresis, Odiaeresis ] };\n"
	"\tkey <AC11> { [ adiaeresis, Adiaeresis ] };\n"
	"\tkey <TLDE> { [ dead_circumflex, degree ] };\n"
	"\tkey <BKSL> { [ numbersign, apostrophe ] };\n"
	"\tkey <AB01> { [ y, Y ] };\n"
	"\tkey <AB02> { [ x, X ] };\n"
	"\tkey <AB03> { [ c, C ] };\n"
	"\tkey <AB04> { [ v, V ] };\n"
	"\tkey <AB05> { [ b, B ] };\n"
	"\tkey <AB06> { [ n, N ] };\n"
	"\tkey <AB07> { type[group1] = \"FOUR_LEVEL_ALPHABETIC\", [ m, M, mu, NoSymbol ] };\n"
	"\tkey <AB08> { [ comma, semicolon ] };\n"
	"\tkey <AB09> { [ period, colon ] };\n"
	"\tkey <AB10> { [ minus, underscore ] };\n"
	"\tkey <LSGT> { type[group1] = \"FOUR_LEVEL\", [ less, greater, bar, NoSymbol ] };\n"
	"\tkey <RALT> { [ ISO_Level3_Shift ] };\n"
	"\tmodifier_map Mod1 { <LALT> };\n"
	"\tmodifier_map Mod5 { <RALT> };\n";

static const char keymap_symbols_jis[] =
	"xkb_symbols \"jp\" {\n"
	"\tname[group1] = \"Japanese (JIS)\";\n"
	"\tkey <AE01> { [ 1, exclam ] };\n"
	"\tkey <AE02> { [ 2, quotedbl ] };\n"
	"\tkey <AE03> { [ 3, numbersign ] };\n"
	"\tkey <AE04> { [ 4, dollar ] };\n"
	"\tkey <AE05> { [ 5, percent ] };\n"
	"\tkey <AE06> { [ 6, ampersand ] };\n"
	"\tkey <AE07> { [ 7, apostrophe ] };\n"
	"\tkey <AE08> { [ 8, parenleft ] };\n"
	"\tkey <AE09> { [ 9, parenright ] };\n"
	"\tkey <AE10> { [ 0, asciitilde ] };\n"
	"\tkey <AE11> { [ minus, equal ] };\n"
	"\tkey <AE12> { [ asciicircum, asciitilde ] };\n"
	"\tkey <AE13> { [ backslash, bar ] };\n"
	"\tkey <AD01> { [ q, Q ] };\n"
	"\tkey <AD02> { [ w, W ] };\n"
	"\tkey <AD03> { [ e, E ] };\n"
	"\tkey <AD04> { [ r, R ] };\n"
	"\tkey <AD05> { [ t, T ] };\n"
	"\tkey <AD06> { [ y, Y ] };\n"
	"\tkey <AD07> { [ u, U ] };\n"
	"\tkey <AD08> { [ i, I ] };\n"
	"\tkey <AD09> { [ o, O ] };\n"
	"\tkey <AD10> { [ p, P ] };\n"
	"\tkey <AD11> { [ at, grave ] };\n"
	"\tkey <AD12> { [ bracketleft, braceleft ] };\n"
	"\tkey <AC01> { [ a, A ] };\n"
	"\tkey <AC02> { [ s, S ] };\n"
	"\tkey <AC03> { [ d, D ] };\n"
	"\tkey <AC04> { [ f, F ] };\n"
	"\tkey <AC05> { [ g, G ] };\n"
	"\tkey <AC06> { [ h, H ] };\n"
	"\tkey <AC07> { [ j, J ] };\n"
	"\tkey <AC08> { [ k, K ] };\n"
	"\tkey <AC09> { [ l, L ] };\n"
	"\tkey <AC10> { [ semicolon, plus ] };\n"
	"\tkey <AC11> { [ colon, asterisk ] };\n"
	"\tkey <TLDE> { [ Zenkaku_Hankaku ] };\n"
	"\tkey <BKSL> { [ bracketright, braceright ] };\n"
	"\tkey <AB01> { [ z, Z ] };\n"
	"\tkey <AB02> { [ x, X ] };\n"
	"\tkey <AB03> { [ c, C ] };\n"
	"\tkey <AB04> { [ v, V ] };\n"
	"\tkey <AB05> { [ b, B ] };\n"
	"\tkey <AB06> { [ n, N ] };\n"
	"\tkey <AB07> { [ m, M ] };\n"
	"\tkey <AB08> { [ comma, less ] };\n"
	"\tkey <AB09> { [ period, greater ] };\n"
	"\tkey <AB10> { [ slash, question ] };\n"
	"\tkey <AB11> { [ backslash, underscore ] };\n"
	"\tkey <HENK> { [ Henkan_Mode ] };\n"
	"\tkey <MUHE> { [ Muhenkan ] };\n"
	"\tkey <HKTG> { [ Hiragana_Katakana ] };\n"
	"\tkey <LSGT> { [ less, greater ] };\n"
	"\tkey <RALT> { [ Alt_R, Meta_R ] };\n"
	"\tmodifier_map Mod1 { <LALT>, <RALT> };\n";

static const char *const keymap_symbols[KWL_KEYMAP_LAYOUT_COUNT] = {
	keymap_symbols_us,
	keymap_symbols_us_intl,
	keymap_symbols_fr,
	keymap_symbols_es,
	keymap_symbols_de,
	keymap_symbols_jis,
};

static int keymap_fd = -1;
static int keymap_layout = KWL_KEYMAP_LAYOUT_US;
static char keymap_buf[16384];
static size_t keymap_buf_size;

static int
keymap_build(
	int layout)
{
	int n;

	if (layout < 0 || layout >= KWL_KEYMAP_LAYOUT_COUNT)
		layout = KWL_KEYMAP_LAYOUT_US;

	n = snprintf(keymap_buf, sizeof(keymap_buf), "%s%s%s};\n};\n",
	    keymap_header, keymap_symbols[layout], keymap_common_tail);
	if (n <= 0 || (size_t)n >= sizeof(keymap_buf))
		return ENOMEM;

	keymap_buf_size = (size_t)n + 1U;
	return 0;
}

int
kwl_keymap_set_layout(
	int layout)
{
	char path[] = "/tmp/keiland-keymap-XXXXXX";
	ssize_t written;
	int writer;
	int reader;
	int error;

	if (layout < 0 || layout >= KWL_KEYMAP_LAYOUT_COUNT)
		layout = KWL_KEYMAP_LAYOUT_US;

	/* The layout's text. */
	error = keymap_build(layout);
	if (error != 0)
		return error;

	/* A new file of this process's own, with mode 0600, whatever else is in /tmp. */
	writer = mkstemp(path);
	if (writer < 0)
		return errno;

	/* The programs the compositor starts do not get it. */
	(void)fcntl(writer, F_SETFD, FD_CLOEXEC);

	/* The text, with its end. */
	written = write(writer, keymap_buf, keymap_buf_size);
	if (written != (ssize_t)keymap_buf_size) {
		close(writer);
		(void)unlink(path);
		return EIO;
	}

	/* Read only for the clients, and without a name from here. */
	reader = open(path, O_RDONLY | O_CLOEXEC);
	error = errno;
	close(writer);
	(void)unlink(path);
	if (reader < 0)
		return error;

	if (keymap_fd >= 0)
		close(keymap_fd);
	keymap_fd = reader;
	keymap_layout = layout;
	return 0;
}

int
kwl_keymap_open(void)
{
	return kwl_keymap_set_layout(keymap_layout);
}

int
kwl_keymap_has_altgr(void)
{
	return keymap_layout >= KWL_KEYMAP_LAYOUT_US_INTL &&
	    keymap_layout <= KWL_KEYMAP_LAYOUT_DE;
}

int
kwl_keymap_descriptor(
	uint32_t *size)
{
	int copy;

	*size = 0;
	if (keymap_fd < 0)
		return -1;

	copy = fcntl(keymap_fd, F_DUPFD_CLOEXEC, 0);
	if (copy < 0)
		return -1;

	*size = (uint32_t)keymap_buf_size;
	return copy;
}

const char *
kwl_keymap_text(void)
{
	if (keymap_buf_size == 0U)
		(void)keymap_build(keymap_layout);
	return keymap_buf;
}
