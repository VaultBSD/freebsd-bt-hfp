# SPDX-License-Identifier: BSD-2-Clause

SYSDIR?=	/usr/src/sys
BT_HCIDIR=	${.CURDIR}/../../netgraph/bluetooth/hci
.PATH:		${BT_HCIDIR}

CFLAGS+=	-I${.CURDIR}/../.. \
		-I${.CURDIR}/../../netgraph/bluetooth/include \
		-I${BT_HCIDIR}

KMOD=		ng_hci
SRCS=		ng_hci_main.c ng_hci_cmds.c ng_hci_evnt.c \
		ng_hci_ulpi.c ng_hci_misc.c

.include "../Makefile.inc"
.include <bsd.kmod.mk>
