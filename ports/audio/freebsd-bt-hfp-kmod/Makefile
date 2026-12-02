PORTNAME=	freebsd-bt-hfp-kmod
DISTVERSIONPREFIX=	v
DISTVERSION=	0.1.0
CATEGORIES=	audio comms

MAINTAINER=	skynet.vasyl@gmail.com
COMMENT=	FreeBSD eSCO/SCO Bluetooth modules and HFP/HSP audio daemon
WWW=		https://github.com/VaultBSD/freebsd-bt-hfp

LICENSE=	BSD2CLAUSE
LICENSE_FILE=	${WRKSRC}/LICENSE

USES=		kmod
USE_GITHUB=	yes
GH_ACCOUNT=	VaultBSD
GH_PROJECT=	freebsd-bt-hfp
USE_RC_SUBR=	bthfpd

MAKE_ARGS=	SYSDIR=${SRC_BASE}/sys

SUB_FILES=	pkg-message
SUB_LIST+=	KMODDIR=${KMODDIR}

PLIST_FILES=	${KMODDIR}/ng_hci.ko \
		${KMODDIR}/ng_btsocket.ko \
		${KMODDIR}/ng_ubt_hfp.ko \
		sbin/bthfpd \
		sbin/btssp-pair \
		share/man/man8/bthfpd.8.gz

do-install:
	${MKDIR} ${STAGEDIR}${KMODDIR} \
		${STAGEDIR}${PREFIX}/sbin \
		${STAGEDIR}${PREFIX}/share/man/man8
	${INSTALL_KLD} ${WRKSRC}/sys/modules/ng_hci/ng_hci.ko \
		${STAGEDIR}${KMODDIR}/ng_hci.ko
	${INSTALL_KLD} ${WRKSRC}/sys/modules/ng_btsocket/ng_btsocket.ko \
		${STAGEDIR}${KMODDIR}/ng_btsocket.ko
	${INSTALL_KLD} ${WRKSRC}/sys/modules/ng_ubt_hfp/ng_ubt_hfp.ko \
		${STAGEDIR}${KMODDIR}/ng_ubt_hfp.ko
	${INSTALL_PROGRAM} ${WRKSRC}/usr.sbin/bthfpd/bthfpd \
		${STAGEDIR}${PREFIX}/sbin/bthfpd
	${INSTALL_PROGRAM} ${WRKSRC}/usr.sbin/bthfpd/btssp-pair \
		${STAGEDIR}${PREFIX}/sbin/btssp-pair
	${INSTALL_MAN} ${WRKSRC}/usr.sbin/bthfpd/bthfpd.8 \
		${STAGEDIR}${PREFIX}/share/man/man8/bthfpd.8

.include <bsd.port.mk>
