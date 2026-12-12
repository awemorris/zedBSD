/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A header the include test reads (C90 6.8.2).
 *
 * It has no guard, so each inclusion is read again and sets the macro
 * C90_INC_TWO_RESULT from the macro C90_INC_TWO_MODE that the including
 * file has set at that point.  The including file removes the result macro
 * before it includes the header again.
 */

#ifndef C90_INC_TWO_MODE
#define C90_INC_TWO_RESULT 0
#elif C90_INC_TWO_MODE == 1
#define C90_INC_TWO_RESULT 100
#elif C90_INC_TWO_MODE == 2
#define C90_INC_TWO_RESULT 200
#else
#define C90_INC_TWO_RESULT -1
#endif
