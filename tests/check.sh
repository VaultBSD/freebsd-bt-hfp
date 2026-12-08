#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
set -eu

CC=${CC:-cc}
mkdir -p .test

set -- -std=c11 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-omit-frame-pointer \
	-Iusr.sbin/bthfpd
if [ "$(uname -s)" != "FreeBSD" ]; then
	set -- "$@" -Itests/mock_inc -D_DEFAULT_SOURCE
	SDP_LIBS=""
else
	SDP_LIBS="-lbluetooth -lsdp"
fi

"$CC" "$@" usr.sbin/bthfpd/msbc.c tests/test_msbc.c -lm -o .test/test_msbc
"$CC" "$@" usr.sbin/bthfpd/dsp.c tests/test_dsp.c -lm -o .test/test_dsp
"$CC" "$@" usr.sbin/bthfpd/at.c tests/test_at.c -o .test/test_at
"$CC" "$@" usr.sbin/bthfpd/sco.c tests/test_sco.c -o .test/test_sco
"$CC" "$@" tests/test_sco_reassembly.c -o .test/test_sco_reassembly
# shellcheck disable=SC2086
"$CC" "$@" usr.sbin/bthfpd/sdp.c tests/test_sdp.c $SDP_LIBS -o .test/test_sdp
"$CC" "$@" usr.sbin/bthfpd/audio_cuse.c tests/test_audio_cuse.c -lpthread -o .test/test_audio_cuse

./.test/test_msbc
./.test/test_dsp
./.test/test_at
./.test/test_sco
./.test/test_sco_reassembly
./.test/test_sdp
./.test/test_audio_cuse

echo "All host ASan/UBSan tests passed."
