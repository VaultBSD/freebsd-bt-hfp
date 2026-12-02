#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
set -eu

CC=${CC:-cc}
mkdir -p .test

EXTRA_INC=""
EXTRA_DEFS=""
if [ "$(uname -s)" != "FreeBSD" ]; then
	EXTRA_INC="-Itests/mock_inc"
	EXTRA_DEFS="-D_DEFAULT_SOURCE"
fi

CFLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Iusr.sbin/bthfpd $EXTRA_INC $EXTRA_DEFS"

$CC $CFLAGS usr.sbin/bthfpd/msbc.c tests/test_msbc.c -lm -o .test/test_msbc
$CC $CFLAGS usr.sbin/bthfpd/dsp.c tests/test_dsp.c -lm -o .test/test_dsp
$CC $CFLAGS usr.sbin/bthfpd/at.c tests/test_at.c -o .test/test_at
$CC $CFLAGS tests/test_sco_reassembly.c -o .test/test_sco_reassembly

./.test/test_msbc
./.test/test_dsp
./.test/test_at
./.test/test_sco_reassembly

echo "All host ASan/UBSan tests passed."
