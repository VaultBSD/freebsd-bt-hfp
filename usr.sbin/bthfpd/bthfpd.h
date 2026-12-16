/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef _BTHFPD_H_
#define _BTHFPD_H_

#include <sys/types.h>
#ifndef L2CAP_SOCKET_CHECKED
#define L2CAP_SOCKET_CHECKED 1
#endif
#include <bluetooth.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "dsp.h"
#include "msbc.h"
#include "sco.h"

#define BTHFPD_PROFILE_AUTO	0
#define BTHFPD_PROFILE_HFP	1
#define BTHFPD_PROFILE_HSP	2

#define BTHFPD_CODEC_AUTO	0
#define BTHFPD_CODEC_MSBC	1
#define BTHFPD_CODEC_CVSD	2

#define HFP_CODEC_CVSD		1
#define HFP_CODEC_MSBC		2

#define BTHFPD_PCM_RING_FRAMES	16384	/* ~1s at 16 kHz mono */

struct bthfpd_ring {
	int16_t		buf[BTHFPD_PCM_RING_FRAMES];
	uint32_t	head;
	uint32_t	tail;
	uint32_t	count;
};

struct bthfpd_config {
	bdaddr_t	remote_bdaddr;
	char		hci_node[32];
	char		ubt_node[32];
	char		dsp_name[64];
	int		profile_mode;
	int		codec_pref;
	int		ctrl_fd;
	bool		keep_open;
	bool		foreground;
	bool		verbose;
	bool		no_dsp;
};

struct cuse_dev;
struct cuse_methods;

struct bthfpd_state {
	struct bthfpd_config	cfg;
	bdaddr_t		local_bdaddr;
	int			rfcomm_fd;
	int			sco_fd;
	int			ctrl_fd;
	char			ctrl_buf[256];
	size_t			ctrl_len;
	struct cuse_dev		*cdev;
	struct cuse_dev		*mixer_cdev;
	char			dsp_dev_name[80];
	char			mixer_dev_name[80];
	char			dsp_symlink_path[128];
	char			mixer_symlink_path[128];

	pthread_mutex_t		lock;
	pthread_cond_t		sco_cv;
	clockid_t		sco_cv_clock;
	pthread_mutex_t		audio_mtx;
	pthread_cond_t		audio_cv;
	clockid_t		audio_cv_clock;
	int			sco_wakeup_pipe[2];
	int			rfcomm_wakeup_pipe[2];
	int			ctrl_wakeup_pipe[2];

	volatile sig_atomic_t	running;

	int			active_profile;	/* HFP or HSP */
	int			active_codec;	/* HFP_CODEC_CVSD or _MSBC */
	uint32_t		hf_features;
	bool			codec_neg_enabled;
	bool			hf_supports_msbc;
	bool			slc_ready;
	bool			paused;
	bool			sco_active;
	bool			sco_want;
	int			open_clients;
	int			bcs_pending;
	int			bcs_confirmed;

	int			ag_vgs;		/* 0..15 */
	int			ag_vgm;		/* 0..15 */
	int			battery_pct;	/* -1 if unknown */
	_Atomic int		play_vol_pct;	/* 0..100 */
	_Atomic int		rec_vol_pct;	/* 0..100 */
	_Atomic int		mixer_mod_cnt;

	struct bthfpd_ring	tx_ring;	/* DSP write -> BT air */
	struct bthfpd_ring	rx_ring;	/* BT air -> DSP read */
	bool			poll_rx_armed;
	uint32_t		poll_rx_need;
	bool			poll_tx_armed;
	uint32_t		poll_tx_max_count;

	struct msbc_enc		msbc_enc;
	struct msbc_dec		msbc_dec;
	struct bthfpd_dsp	rx_dsp;
};

void	bthfpd_log(int verbose_only, const char *fmt, ...) __printflike(2, 3);
void	bthfpd_wakeup_sco(struct bthfpd_state *st);
void	bthfpd_wakeup_all(struct bthfpd_state *st);
void	bthfpd_timespec_add_ns(struct timespec *ts, long ns);

/* sdp.c */
struct sdp_attr;

int	bthfpd_sdp_select_channel(const struct sdp_attr *values,
	    uint32_t nvalues, uint16_t service_uuid);
int	bthfpd_sdp_discover(const bdaddr_t *local, const bdaddr_t *remote,
	    uint8_t *hfp_chan, uint8_t *hsp_chan);

/* audio_cuse.c */
int	bthfpd_audio_init(struct bthfpd_state *st);
void	bthfpd_audio_shutdown(struct bthfpd_state *st);
const struct cuse_methods *bthfpd_audio_cuse_methods(void);
const struct cuse_methods *bthfpd_mixer_cuse_methods(void);
int	bthfpd_clamp_vol_pct(int pct);
int	bthfpd_oss_vol_to_pct(int val);
void	bthfpd_apply_play_volume(int16_t *pcm, size_t samples, int vol_pct);
void	bthfpd_apply_rec_volume(int16_t *pcm, size_t samples, int vol_pct);
void	bthfpd_audio_push_rx(struct bthfpd_state *st, const int16_t *samples,
	    size_t count);
bool	bthfpd_audio_tx_notify_locked(struct bthfpd_state *st, bool popped);
void	bthfpd_ring_push(struct bthfpd_ring *r, const int16_t *samples,
	    size_t count);
size_t	bthfpd_ring_pop(struct bthfpd_ring *r, int16_t *samples, size_t count);

#endif /* !_BTHFPD_H_ */
