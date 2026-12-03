# SPDX-License-Identifier: BSD-2-Clause

SYSDIR?=	/usr/src/sys
DEVUBTDIR=	${.CURDIR}/../../netgraph/bluetooth/drivers/ubt
.PATH:		${DEVUBTDIR}

CFLAGS+=	-I${.CURDIR}/../.. \
		-I${.CURDIR}/../../netgraph/bluetooth/include \
		-I${DEVUBTDIR}

KMOD=		ng_ubt_hfp
SRCS=		ng_ubt.c ng_ubt_intel.c ng_ubt_rtl.c opt_bus.h opt_usb.h \
		device_if.h bus_if.h usb_if.h usbdevs.h

.include "../Makefile.inc"
.include <bsd.kmod.mk>
