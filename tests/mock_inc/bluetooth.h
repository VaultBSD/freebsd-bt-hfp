/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Host mock header for non-FreeBSD CI unit tests.
 */

#ifndef _MOCK_BLUETOOTH_H_
#define _MOCK_BLUETOOTH_H_

#include <stdint.h>

#ifndef __printflike
#define __printflike(a, b)
#endif

typedef struct {
	uint8_t b[6];
} bdaddr_t;

#endif /* !_MOCK_BLUETOOTH_H_ */
