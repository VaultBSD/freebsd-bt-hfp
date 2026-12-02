# SPDX-License-Identifier: BSD-2-Clause

.MAKEFLAGS: SYSDIR=${SYSDIR:U/usr/src/sys}

SUBDIR=	sys/modules/ng_hci \
	sys/modules/ng_btsocket \
	sys/modules/ng_ubt_hfp \
	usr.sbin/bthfpd

.include <bsd.subdir.mk>
