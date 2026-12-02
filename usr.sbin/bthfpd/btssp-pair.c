/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <sys/types.h>
#include <sys/endian.h>

#define L2CAP_SOCKET_CHECKED 1
#include <bluetooth.h>
#include <err.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define HCI_CMD(ogf, ocf)	NG_HCI_OPCODE((ogf), (ocf))
#ifndef NG_HCI_EVENT_IO_CAPABILITY_RESP
#define NG_HCI_EVENT_IO_CAPABILITY_RESP		0x32
#endif
#ifndef NG_HCI_OCF_READ_SIMPLE_PAIRING
#define NG_HCI_OCF_READ_SIMPLE_PAIRING		0x0055
#endif
#ifndef NG_HCI_OCF_READ_SECURE_CONNECTIONS_HOST_SUPPORT
#define NG_HCI_OCF_READ_SECURE_CONNECTIONS_HOST_SUPPORT	0x0079
#endif
#define SSP_PAIR_TIMEOUT_SEC	25

static volatile sig_atomic_t stop;

static void
on_sig(int sig __unused)
{

	stop = 1;
}

static int
hci_cmd(int fd, uint16_t opcode, void *param, size_t plen, void *rp,
    size_t rlen)
{
	struct bt_devreq req;

	memset(&req, 0, sizeof(req));
	req.opcode = opcode;
	req.cparam = param;
	req.clen = plen;
	req.rparam = rp;
	req.rlen = rlen;

	if (bt_devreq(fd, &req, 5) < 0)
		return (-1);
	if (rlen > 0 && ((uint8_t *)rp)[0] != 0) {
		warnx("HCI cmd %#04x returned status %#02x", opcode,
		    ((uint8_t *)rp)[0]);
		errno = EIO;
		return (-1);
	}
	return (0);
}

static void
send_auth_req(int fd, uint16_t handle)
{
	ng_hci_auth_req_cp cp;

	cp.con_handle = htole16(handle);
	if (bt_devsend(fd, HCI_CMD(NG_HCI_OGF_LINK_CONTROL,
	    NG_HCI_OCF_AUTH_REQ), &cp, sizeof(cp)) < 0)
		warn("bt_devsend(AUTH_REQ handle=%#x)", handle);
	else {
		printf("Sent Authentication_Requested for handle=%#x\n",
		    handle);
		fflush(stdout);
	}
}

static void
save_hcsecd_entry(const bdaddr_t *bdaddr, const uint8_t key[16])
{
	FILE *fp;
	char addr[32];
	int i;

	bt_ntoa(bdaddr, addr);
	fp = fopen("/etc/bluetooth/hcsecd.conf", "a");
	if (fp == NULL) {
		warn("fopen(/etc/bluetooth/hcsecd.conf)");
		return;
	}
	fprintf(fp, "\ndevice {\n\tbdaddr\t%s;\n\tname\t\"AirPods Pro 2\";\n"
	    "\tkey\t0x", addr);
	for (i = 0; i < 16; i++)
		fprintf(fp, "%02x", key[i]);
	fprintf(fp, ";\n\tpin\tnopin;\n}\n");
	fclose(fp);
	printf("Appended link key for %s to /etc/bluetooth/hcsecd.conf\n", addr);
}

static void
usage(void)
{

	fprintf(stderr, "usage: btssp-pair [-u hci_node] [-H con_handle] -d bdaddr\n");
	exit(1);
}

int
main(int argc, char **argv)
{
	struct bt_devfilter flt;
	bdaddr_t target, local;
	const char *node = "ubt0hci";
	uint64_t evmask;
	uint8_t ssp_mode = 1, sc_host = 1, auth_en = 0, zero = 0;
	uint8_t orig_scan = 0x02, scan_rp[2], rp = 0;
	int ch, fd, got_key = 0, has_target = 0;
	uint16_t con_handle = 0;
	uint8_t link_key[16];
	struct sockaddr_l2cap l2sa;
	struct timespec now, start;
	int l2fd = -1;

	memset(&target, 0, sizeof(target));
	while ((ch = getopt(argc, argv, "H:d:u:")) != -1) {
		switch (ch) {
		case 'H':
			con_handle = (uint16_t)strtoul(optarg, NULL, 0);
			break;
		case 'd':
			if (!bt_aton(optarg, &target))
				errx(1, "invalid bdaddr: %s", optarg);
			has_target = 1;
			break;
		case 'u':
			node = optarg;
			break;
		default:
			usage();
		}
	}
	if (!has_target)
		usage();

	if (bt_devaddr(node, &local) < 0)
		err(1, "bt_devaddr(%s)", node);

	fd = bt_devopen(node);
	if (fd < 0)
		err(1, "bt_devopen(%s)", node);

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);

	evmask = htole64(0x3dbff807fffbffffULL);
	if (hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
	    NG_HCI_OCF_SET_EVENT_MASK), &evmask, sizeof(evmask),
	    &rp, sizeof(rp)) < 0)
		warn("Set_Event_Mask");

	memset(scan_rp, 0, sizeof(scan_rp));
	if (hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
	    NG_HCI_OCF_READ_SCAN_ENABLE), NULL, 0,
	    scan_rp, sizeof(scan_rp)) == 0)
		orig_scan = scan_rp[1];

	memset(scan_rp, 0, sizeof(scan_rp));
	(void)hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
	    NG_HCI_OCF_READ_SIMPLE_PAIRING), NULL, 0,
	    scan_rp, sizeof(scan_rp));
	ssp_mode = scan_rp[1];

	memset(scan_rp, 0, sizeof(scan_rp));
	(void)hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
	    NG_HCI_OCF_READ_SECURE_CONNECTIONS_HOST_SUPPORT), NULL, 0,
	    scan_rp, sizeof(scan_rp));
	sc_host = scan_rp[1];

	(void)hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
	    NG_HCI_OCF_WRITE_AUTH_ENABLE), &auth_en, sizeof(auth_en),
	    &rp, sizeof(rp));

	if (ssp_mode != 1 || sc_host != 1) {
		if (orig_scan != 0)
			(void)hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
			    NG_HCI_OCF_WRITE_SCAN_ENABLE), &zero, sizeof(zero),
			    &rp, sizeof(rp));
		if (ssp_mode != 1) {
			uint8_t on = 1;

			if (hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
			    NG_HCI_OCF_WRITE_SIMPLE_PAIRING), &on, sizeof(on),
			    &rp, sizeof(rp)) < 0)
				warn("Write_Simple_Pairing_Mode");
		}
		if (sc_host != 1) {
			uint8_t on = 1;

			(void)hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
			    NG_HCI_OCF_WRITE_SECURE_CONNECTIONS_HOST_SUPPORT),
			    &on, sizeof(on), &rp, sizeof(rp));
		}
		if (orig_scan != 0)
			(void)hci_cmd(fd, HCI_CMD(NG_HCI_OGF_HC_BASEBAND,
			    NG_HCI_OCF_WRITE_SCAN_ENABLE), &orig_scan,
			    sizeof(orig_scan), &rp, sizeof(rp));
	}

	memset(&flt, 0, sizeof(flt));
	bt_devfilter_pkt_set(&flt, NG_HCI_EVENT_PKT);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_CON_COMPL);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_COMMAND_STATUS);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_IO_CAPABILITY_REQUEST);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_IO_CAPABILITY_RESP);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_USER_CONFIRMATION_REQUEST);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_SIMPLE_PAIRING_COMPLETE);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_LINK_KEY_NOTIFICATION);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_LINK_KEY_REQ);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_PIN_CODE_REQ);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_AUTH_COMPL);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_ENCRYPTION_CHANGE);
	bt_devfilter_evt_set(&flt, NG_HCI_EVENT_DISCON_COMPL);
	if (bt_devfilter(fd, &flt, NULL) < 0)
		err(1, "bt_devfilter");

	if (con_handle != 0) {
		send_auth_req(fd, con_handle);
	} else {
		/* Trigger ACL + SDP connection non-blockingly so SSP events run. */
		l2fd = socket(PF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK,
		    BLUETOOTH_PROTO_L2CAP);
		if (l2fd >= 0) {
			memset(&l2sa, 0, sizeof(l2sa));
			l2sa.l2cap_len = sizeof(l2sa);
			l2sa.l2cap_family = AF_BLUETOOTH;
			memcpy(&l2sa.l2cap_bdaddr, &target,
			    sizeof(l2sa.l2cap_bdaddr));
			l2sa.l2cap_psm = htole16(NG_L2CAP_PSM_SDP);
			printf("Connecting SDP (non-blocking) to trigger SSP pairing...\n");
			fflush(stdout);
			if (connect(l2fd, (struct sockaddr *)&l2sa,
			    sizeof(l2sa)) < 0 && errno != EINPROGRESS)
				warn("L2CAP SDP connect");
		}
	}

	clock_gettime(CLOCK_MONOTONIC, &start);
	while (!stop && !got_key) {
		uint8_t buf[258];
		ssize_t n;
		ng_hci_event_pkt_t *hdr;

		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec - start.tv_sec >= SSP_PAIR_TIMEOUT_SEC) {
			fprintf(stderr, "btssp-pair: timed out after %ds\n",
			    SSP_PAIR_TIMEOUT_SEC);
			break;
		}

		n = bt_devrecv(fd, buf, sizeof(buf), 1);
		if (n < 0) {
			if (errno == ETIMEDOUT || errno == EINTR)
				continue;
			break;
		}
		if ((size_t)n < sizeof(*hdr))
			continue;
		hdr = (ng_hci_event_pkt_t *)buf;
		if (hdr->type != NG_HCI_EVENT_PKT)
			continue;

		switch (hdr->event) {
		case NG_HCI_EVENT_COMMAND_STATUS: {
			ng_hci_command_status_ep *ep =
			    (ng_hci_command_status_ep *)(hdr + 1);
			if (ep->status != 0) {
				printf("Command Status: opcode=%#x status=%#x\n",
				    le16toh(ep->opcode), ep->status);
				fflush(stdout);
			}
			break;
		}
		case NG_HCI_EVENT_CON_COMPL: {
			ng_hci_con_compl_ep *ep =
			    (ng_hci_con_compl_ep *)(hdr + 1);
			uint16_t h = le16toh(ep->con_handle);

			printf("Connection Complete: status=%#x handle=%#x\n",
			    ep->status, h);
			fflush(stdout);
			if (ep->status == 0 &&
			    memcmp(&ep->bdaddr, &target, sizeof(target)) == 0)
				send_auth_req(fd, h);
			break;
		}
		case NG_HCI_EVENT_IO_CAPABILITY_REQUEST: {
			ng_hci_io_capability_request_ep *ep =
			    (ng_hci_io_capability_request_ep *)(hdr + 1);
			ng_hci_io_capability_request_reply_cp cp;
			ng_hci_io_capability_request_reply_rp rply;

			memset(&cp, 0, sizeof(cp));
			memcpy(&cp.bdaddr, &ep->bdaddr, sizeof(cp.bdaddr));
			cp.io_capability = 0x03;	/* NoInputNoOutput */
			cp.oob_data_present = 0x00;
			cp.authentication_requirements = 0x02; /* General */
			hci_cmd(fd, HCI_CMD(NG_HCI_OGF_LINK_CONTROL,
			    NG_HCI_IO_CAPABILITY_REQUEST_REPLY),
			    &cp, sizeof(cp), &rply, sizeof(rply));
			printf("Replied IO Capability (NoInputNoOutput, General Bonding)\n");
			fflush(stdout);
			break;
		}
		case NG_HCI_EVENT_IO_CAPABILITY_RESP:
			printf("Received remote IO Capability Response\n");
			fflush(stdout);
			break;
		case NG_HCI_EVENT_USER_CONFIRMATION_REQUEST: {
			ng_hci_user_confirmation_request_ep *ep =
			    (ng_hci_user_confirmation_request_ep *)(hdr + 1);
			ng_hci_user_confirmation_request_reply_cp cp;
			ng_hci_user_confirmation_request_reply_rp rply;

			memset(&cp, 0, sizeof(cp));
			memcpy(&cp.bdaddr, &ep->bdaddr, sizeof(cp.bdaddr));
			hci_cmd(fd, HCI_CMD(NG_HCI_OGF_LINK_CONTROL,
			    NG_HCI_USER_CONFIRMATION_REQUEST_REPLY),
			    &cp, sizeof(cp), &rply, sizeof(rply));
			printf("Auto-confirmed SSP numeric comparison\n");
			fflush(stdout);
			break;
		}
		case NG_HCI_EVENT_LINK_KEY_REQ: {
			ng_hci_link_key_neg_rep_cp cp;
			ng_hci_link_key_neg_rep_rp rply;
			bdaddr_t *bd = (bdaddr_t *)(hdr + 1);

			if (memcmp(bd, &target, sizeof(target)) != 0)
				break;
			memcpy(&cp.bdaddr, bd, sizeof(cp.bdaddr));
			hci_cmd(fd, HCI_CMD(NG_HCI_OGF_LINK_CONTROL,
			    NG_HCI_OCF_LINK_KEY_NEG_REP),
			    &cp, sizeof(cp), &rply, sizeof(rply));
			printf("Replied Link_Key_Negative_Reply\n");
			fflush(stdout);
			break;
		}
		case NG_HCI_EVENT_SIMPLE_PAIRING_COMPLETE: {
			ng_hci_simple_pairing_complete_ep *ep =
			    (ng_hci_simple_pairing_complete_ep *)(hdr + 1);
			printf("Simple Pairing Complete: status=%#x\n",
			    ep->status);
			fflush(stdout);
			break;
		}
		case NG_HCI_EVENT_AUTH_COMPL: {
			ng_hci_auth_compl_ep *ep =
			    (ng_hci_auth_compl_ep *)(hdr + 1);
			printf("Authentication Complete: handle=%#x status=%#x\n",
			    le16toh(ep->con_handle), ep->status);
			fflush(stdout);
			break;
		}
		case NG_HCI_EVENT_ENCRYPTION_CHANGE: {
			ng_hci_encryption_change_ep *ep =
			    (ng_hci_encryption_change_ep *)(hdr + 1);
			printf("Encryption Change: handle=%#x status=%#x enc=%u\n",
			    le16toh(ep->con_handle), ep->status,
			    ep->encryption_enable);
			fflush(stdout);
			break;
		}
		case NG_HCI_EVENT_DISCON_COMPL: {
			ng_hci_discon_compl_ep *ep =
			    (ng_hci_discon_compl_ep *)(hdr + 1);
			printf("Disconnect Complete: handle=%#x status=%#x reason=%#x\n",
			    le16toh(ep->con_handle), ep->status, ep->reason);
			fflush(stdout);
			break;
		}
		case NG_HCI_EVENT_LINK_KEY_NOTIFICATION: {
			ng_hci_link_key_notification_ep *ep =
			    (ng_hci_link_key_notification_ep *)(hdr + 1);
			if (memcmp(&ep->bdaddr, &target, sizeof(target)) == 0) {
				memcpy(link_key, ep->key, sizeof(link_key));
				got_key = 1;
				save_hcsecd_entry(&target, link_key);
			}
			break;
		}
		}
	}

	if (l2fd >= 0)
		close(l2fd);
	bt_devclose(fd);
	return (got_key ? 0 : 1);
}
