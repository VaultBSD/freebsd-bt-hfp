# SPDX-License-Identifier: BSD-2-Clause

SYSDIR?=	/usr/src/sys
BT_SOCKDIR=	${.CURDIR}/../../netgraph/bluetooth/socket
.PATH:		${BT_SOCKDIR}

CFLAGS+=	-I${.CURDIR}/../.. \
		-I${.CURDIR}/../../netgraph/bluetooth/include

KMOD=		ng_btsocket
SRCS=		ng_btsocket.c \
		ng_btsocket_hci_raw.c \
		ng_btsocket_l2cap_raw.c \
		ng_btsocket_l2cap.c \
		ng_btsocket_rfcomm.c \
		ng_btsocket_sco.c

EXPORT_SYMS=	YES

.include "../Makefile.inc"
.include <bsd.kmod.mk>
