/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How the tests reach the parts of the controller that belong to a link.
 *
 * A controller keeps the bus, the data ports and the manager of each link it
 * uses, and the codec knows which link it is on.  A test that looks at the
 * bus or the ports of the codec goes through these helpers, so the way the
 * controller keeps them can change without every test changing with it.
 */

#ifndef ACE_TEST_H
#define ACE_TEST_H

#include "ace-internal.h"

/* The link the first codec of the controller is on. */
static __inline struct ace_link *
ace_test_link(
	struct ace_controller *ctl)
{
	return &ctl->links[ctl->fn[0].link];
}

/* The bus of the first codec's link. */
static __inline struct sdw_bus *
ace_test_bus(
	struct ace_controller *ctl)
{
	return &ace_test_link(ctl)->bus;
}

/* The data ports of the first codec's link. */
static __inline struct sdw_ports *
ace_test_ports(
	struct ace_controller *ctl)
{
	return &ace_test_link(ctl)->ports;
}

/* The device number the bus gave the first codec. */
static __inline unsigned
ace_test_codec_dev(
	struct ace_controller *ctl)
{
	return ctl->fn[0].dev_num;
}

#endif
