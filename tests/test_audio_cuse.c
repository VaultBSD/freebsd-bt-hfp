/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <sys/param.h>
#include <sys/soundcard.h>

#include <assert.h>
#include <cuse.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bthfpd.h"

struct cuse_dev {
	void	*priv0;
	void	*per_file;
};

static uint64_t g_wakeups;
static uint64_t g_sco_wakeups;

int
cuse_init(void)
{

	return (CUSE_ERR_NONE);
}

int
cuse_uninit(void)
{

	return (CUSE_ERR_NONE);
}

struct cuse_dev *
cuse_dev_create(const struct cuse_methods *mtod, void *priv0, void *priv1,
    uid_t uid, gid_t gid, int perm, const char *fmt, ...)
{
	struct cuse_dev *dev;

	(void)mtod;
	(void)priv1;
	(void)uid;
	(void)gid;
	(void)perm;
	(void)fmt;
	dev = calloc(1, sizeof(*dev));
	if (dev != NULL)
		dev->priv0 = priv0;
	return (dev);
}

void
cuse_dev_destroy(struct cuse_dev *dev)
{

	free(dev);
}

void *
cuse_dev_get_priv0(struct cuse_dev *dev)
{

	return (dev->priv0);
}

int
cuse_wait_and_process(void)
{

	return (CUSE_ERR_NONE);
}

void
cuse_dev_set_per_file_handle(struct cuse_dev *dev, void *handle)
{

	dev->per_file = handle;
}

void *
cuse_dev_get_per_file_handle(struct cuse_dev *dev)
{

	return (dev->per_file);
}

int
cuse_copy_out(const void *src, void *user_dst, int len)
{

	memcpy(user_dst, src, (size_t)len);
	return (CUSE_ERR_NONE);
}

int
cuse_copy_in(const void *user_src, void *dst, int len)
{

	memcpy(dst, user_src, (size_t)len);
	return (CUSE_ERR_NONE);
}

int
cuse_got_peer_signal(void)
{

	return (1);
}

void
cuse_poll_wakeup(void)
{

	g_wakeups++;
}

void
bthfpd_log(int verbose_only, const char *fmt, ...)
{
	(void)verbose_only;
	(void)fmt;
}

void
bthfpd_wakeup_sco(struct bthfpd_state *st)
{
	(void)st;
	g_sco_wakeups++;
}

void
bthfpd_wakeup_all(struct bthfpd_state *st)
{
	(void)st;
}

void
bthfpd_timespec_add_ns(struct timespec *ts, long ns)
{

	ts->tv_nsec += ns;
	while (ts->tv_nsec >= 1000000000L) {
		ts->tv_nsec -= 1000000000L;
		ts->tv_sec++;
	}
}

static void
init_state(struct bthfpd_state *st, int codec)
{

	memset(st, 0, sizeof(*st));
	st->running = 1;
	st->active_codec = codec;
	st->audio_cv_clock = CLOCK_MONOTONIC;
	atomic_init(&st->play_vol_pct, 100);
	atomic_init(&st->rec_vol_pct, 100);
	atomic_init(&st->mixer_mod_cnt, 0);
	snprintf(st->cfg.dsp_name, sizeof(st->cfg.dsp_name), "dsp.bthfp");
	pthread_mutex_init(&st->lock, NULL);
	pthread_cond_init(&st->sco_cv, NULL);
	pthread_mutex_init(&st->audio_mtx, NULL);
	pthread_cond_init(&st->audio_cv, NULL);
	g_wakeups = 0;
	g_sco_wakeups = 0;
}

static void
fini_state(struct bthfpd_state *st)
{

	pthread_cond_destroy(&st->audio_cv);
	pthread_mutex_destroy(&st->audio_mtx);
	pthread_cond_destroy(&st->sco_cv);
	pthread_mutex_destroy(&st->lock);
}

static void
setup_pulse_client(const struct cuse_methods *m, struct cuse_dev *dev,
    int rate, int channels, int frag_shift)
{
	int arg;

	assert(m->cm_open(dev, CUSE_FFLAG_READ | CUSE_FFLAG_WRITE |
	    CUSE_FFLAG_NONBLOCK) == CUSE_ERR_NONE);
	arg = (4 << 16) | frag_shift;
	assert(m->cm_ioctl(dev, 0, SNDCTL_DSP_SETFRAGMENT, &arg) ==
	    CUSE_ERR_NONE);
	arg = AFMT_S16_LE;
	assert(m->cm_ioctl(dev, 0, SNDCTL_DSP_SETFMT, &arg) == CUSE_ERR_NONE);
	arg = channels;
	assert(m->cm_ioctl(dev, 0, SNDCTL_DSP_CHANNELS, &arg) ==
	    CUSE_ERR_NONE);
	arg = rate;
	assert(m->cm_ioctl(dev, 0, SNDCTL_DSP_SPEED, &arg) == CUSE_ERR_NONE);
	arg = 1;
	assert(m->cm_ioctl(dev, 0, FIONBIO, &arg) == CUSE_ERR_NONE);
}

static void
test_rx_poll_and_spin_prevention(void)
{
	const struct cuse_methods *m = bthfpd_audio_cuse_methods();
	struct bthfpd_state st;
	struct cuse_dev dev;
	audio_buf_info bi;
	int16_t pcm[256];
	uint8_t readbuf[512];
	int i, revents, r;
	uint64_t eagain_cnt = 0;
	uint64_t spurious_wakeups = 0;

	init_state(&st, HFP_CODEC_MSBC);
	memset(&dev, 0, sizeof(dev));
	dev.priv0 = &st;
	setup_pulse_client(m, &dev, 16000, 1, 9); /* 512B frags = 256 samples */

	for (i = 0; i < 120; i++)
		pcm[i] = (int16_t)(i + 1);

	/* Initially empty: no POLLIN, GETISPACE = 0 frags, non-blocking read EAGAIN. */
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ) == CUSE_POLL_NONE);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.fragsize == 512 && bi.bytes == 0 && bi.fragments == 0);
	assert(m->cm_read(&dev, CUSE_FFLAG_NONBLOCK, readbuf, 512) ==
	    CUSE_ERR_WOULDBLOCK);

	/* 120 samples (< 256): MUST NOT signal POLLIN or wake CUSE poller! */
	bthfpd_audio_push_rx(&st, pcm, 120);
	assert(g_wakeups == 0);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 240 && bi.fragments == 0);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ) == CUSE_POLL_NONE);
	assert(m->cm_read(&dev, CUSE_FFLAG_NONBLOCK, readbuf, 512) ==
	    CUSE_ERR_WOULDBLOCK);

	/* 240 samples (< 256): STILL MUST NOT signal POLLIN or wake poller! */
	bthfpd_audio_push_rx(&st, pcm, 120);
	assert(g_wakeups == 0);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 480 && bi.fragments == 0);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ) == CUSE_POLL_NONE);

	/* 360 samples (>= 256): wakes poller once, POLLIN set, GETISPACE = 1 frag. */
	bthfpd_audio_push_rx(&st, pcm, 120);
	assert(g_wakeups == 1);
	revents = m->cm_poll(&dev, 0, CUSE_POLL_READ);
	assert(revents == CUSE_POLL_READ);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 720 && bi.fragments == 1);

	/* Reading 512B succeeds and leaves 104 samples; re-polling MUST sleep! */
	r = m->cm_read(&dev, CUSE_FFLAG_NONBLOCK, readbuf, 512);
	assert(r == 512);
	assert(st.rx_ring.count == 104);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ) == CUSE_POLL_NONE);

	/* Run 200 mSBC push iterations emulating PulseAudio module-oss poll loop. */
	for (i = 0; i < 200; i++) {
		uint64_t prev_w = g_wakeups;

		bthfpd_audio_push_rx(&st, pcm, 120);
		if (g_wakeups > prev_w) {
			revents = m->cm_poll(&dev, 0, CUSE_POLL_READ);
			if ((revents & CUSE_POLL_READ) == 0)
				spurious_wakeups++;
		} else {
			revents = m->cm_poll(&dev, 0, CUSE_POLL_READ);
		}
		if ((revents & CUSE_POLL_READ) != 0) {
			assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE,
			    &bi) == CUSE_ERR_NONE);
			assert(bi.fragments >= 1);
			r = m->cm_read(&dev, CUSE_FFLAG_NONBLOCK, readbuf, 512);
			if (r == CUSE_ERR_WOULDBLOCK)
				eagain_cnt++;
			assert(r == 512);
		}
	}
	assert(eagain_cnt == 0);
	assert(spurious_wakeups == 0);

	assert(m->cm_close(&dev, 0) == CUSE_ERR_NONE);
	fini_state(&st);
}

static void
test_rate_mismatch_scaling(void)
{
	const struct cuse_methods *m = bthfpd_audio_cuse_methods();
	struct bthfpd_state st;
	struct cuse_dev dev;
	audio_buf_info bi;
	int16_t pcm[512];
	uint8_t buf[512];
	int i, delay, w, r;

	for (i = 0; i < 512; i++)
		pcm[i] = (int16_t)(i - 256);

	/* Case A: 8kHz CVSD SCO with 16kHz OSS client (512B = 256 client -> 128 SCO). */
	init_state(&st, HFP_CODEC_CVSD);
	memset(&dev, 0, sizeof(dev));
	dev.priv0 = &st;
	setup_pulse_client(m, &dev, 16000, 1, 9);

	bthfpd_audio_push_rx(&st, pcm, 120);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ) == CUSE_POLL_NONE);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 480 && bi.fragments == 0);

	bthfpd_audio_push_rx(&st, pcm, 8); /* 128 SCO -> 256 client frames */
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ) == CUSE_POLL_READ);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 512 && bi.fragments == 1);
	assert(m->cm_read(&dev, CUSE_FFLAG_NONBLOCK, buf, 512) == 512);
	assert(st.rx_ring.count == 0);

	assert(m->cm_close(&dev, 0) == CUSE_ERR_NONE);
	fini_state(&st);

	/* Case B: 16kHz mSBC SCO with 8kHz OSS client (512B = 256 client -> 512 SCO). */
	init_state(&st, HFP_CODEC_MSBC);
	memset(&dev, 0, sizeof(dev));
	dev.priv0 = &st;
	setup_pulse_client(m, &dev, 8000, 1, 9);

	bthfpd_audio_push_rx(&st, pcm, 256);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 256 && bi.fragments == 0);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ) == CUSE_POLL_NONE);

	bthfpd_audio_push_rx(&st, pcm, 256); /* 512 SCO -> 256 client -> 512B */
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 512 && bi.fragments == 1);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ) == CUSE_POLL_READ);
	assert(m->cm_read(&dev, CUSE_FFLAG_NONBLOCK, buf, 512) == 512);

	assert(m->cm_close(&dev, 0) == CUSE_ERR_NONE);
	fini_state(&st);

	/* Case C: 44.1kHz non-multiple client against 16kHz mSBC RX/TX. */
	init_state(&st, HFP_CODEC_MSBC);
	memset(&dev, 0, sizeof(dev));
	dev.priv0 = &st;
	setup_pulse_client(m, &dev, 44100, 1, 9);

	memset(buf, 0, sizeof(buf));
	for (i = 0; i < 40; i++) {
		int p = m->cm_poll(&dev, 0, CUSE_POLL_WRITE);

		assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETOSPACE, &bi) ==
		    CUSE_ERR_NONE);
		if ((p & CUSE_POLL_WRITE) != 0) {
			assert(bi.fragments >= 1);
			w = m->cm_write(&dev, CUSE_FFLAG_NONBLOCK, buf, 512);
			assert(w == 512);
		} else {
			assert(bi.fragments == 0);
			break;
		}
	}
	assert(st.tx_ring.count <= 16 * 92 + 92);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETODELAY, &delay) ==
	    CUSE_ERR_NONE);
	assert(delay <= 512 * 16 + 512);

	for (i = 1; i <= 300; i++) {
		int p;

		bthfpd_audio_push_rx(&st, pcm, 1);
		p = m->cm_poll(&dev, 0, CUSE_POLL_READ);
		assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
		    CUSE_ERR_NONE);
		if ((p & CUSE_POLL_READ) != 0) {
			assert(bi.fragments >= 1);
			r = m->cm_read(&dev, CUSE_FFLAG_NONBLOCK, buf, 512);
			assert(r == 512);
		} else {
			assert(bi.fragments == 0);
		}
	}

	assert(m->cm_close(&dev, 0) == CUSE_ERR_NONE);
	fini_state(&st);
}

static void
test_tx_watermarks_and_wakeups(void)
{
	const struct cuse_methods *m = bthfpd_audio_cuse_methods();
	struct bthfpd_state st;
	struct cuse_dev dev;
	audio_buf_info bi;
	uint8_t writebuf[8192];
	int16_t tmp[120];
	int i, delay;
	bool wake;

	init_state(&st, HFP_CODEC_MSBC);
	memset(&dev, 0, sizeof(dev));
	dev.priv0 = &st;
	setup_pulse_client(m, &dev, 16000, 1, 9); /* 16 * 512 = 8192B = 4096 SCO */

	memset(writebuf, 0x11, sizeof(writebuf));
	for (i = 0; i < 16; i++) {
		assert(m->cm_poll(&dev, 0, CUSE_POLL_WRITE) == CUSE_POLL_WRITE);
		assert(m->cm_write(&dev, CUSE_FFLAG_NONBLOCK, writebuf, 512) ==
		    512);
	}
	assert(st.tx_ring.count == 4096);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETODELAY, &delay) ==
	    CUSE_ERR_NONE);
	assert(delay == 8192);

	/* TX buffer capped at 4096 frames (not 16384!), POLLOUT drops & arms wakeup. */
	assert(m->cm_poll(&dev, 0, CUSE_POLL_WRITE) == CUSE_POLL_NONE);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETOSPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 0 && bi.fragments == 0);
	assert(m->cm_write(&dev, CUSE_FFLAG_NONBLOCK, writebuf, 512) ==
	    CUSE_ERR_WOULDBLOCK);
	assert(st.poll_tx_armed);

	/* Pop 120 samples (avail 120 < 256): MUST NOT wake poller! */
	pthread_mutex_lock(&st.audio_mtx);
	assert(bthfpd_ring_pop(&st.tx_ring, tmp, 120) == 120);
	wake = bthfpd_audio_tx_notify_locked(&st, true);
	pthread_mutex_unlock(&st.audio_mtx);
	assert(!wake);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_WRITE) == CUSE_POLL_NONE);

	/* Pop 120 more (avail 240 < 256): STILL MUST NOT wake poller! */
	pthread_mutex_lock(&st.audio_mtx);
	assert(bthfpd_ring_pop(&st.tx_ring, tmp, 120) == 120);
	wake = bthfpd_audio_tx_notify_locked(&st, true);
	pthread_mutex_unlock(&st.audio_mtx);
	assert(!wake);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_WRITE) == CUSE_POLL_NONE);

	/* Pop 120 more (avail 360 >= 256): MUST signal wakeup & accept write(512). */
	pthread_mutex_lock(&st.audio_mtx);
	assert(bthfpd_ring_pop(&st.tx_ring, tmp, 120) == 120);
	wake = bthfpd_audio_tx_notify_locked(&st, true);
	pthread_mutex_unlock(&st.audio_mtx);
	assert(wake);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_WRITE) == CUSE_POLL_WRITE);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETOSPACE, &bi) ==
	    CUSE_ERR_NONE);
	assert(bi.bytes == 720 && bi.fragments == 1);
	assert(m->cm_write(&dev, CUSE_FFLAG_NONBLOCK, writebuf, 512) == 512);

	/* Large 8192B (4096 mono frames) transfer is not clipped/corrupted at 2048. */
	pthread_mutex_lock(&st.audio_mtx);
	st.tx_ring.head = st.tx_ring.tail = st.tx_ring.count = 0;
	for (i = 0; i < 4096; i++)
		tmp[0] = (int16_t)i, bthfpd_ring_push(&st.rx_ring, &tmp[0], 1);
	pthread_mutex_unlock(&st.audio_mtx);
	assert(m->cm_write(&dev, CUSE_FFLAG_NONBLOCK, writebuf, 8192) == 8192);
	assert(st.tx_ring.count == 4096);
	assert(m->cm_read(&dev, CUSE_FFLAG_NONBLOCK, writebuf, 8192) == 8192);
	{
		int16_t *out = (int16_t *)(void *)writebuf;

		assert(out[0] == 0 && out[2047] == 2047 && out[4095] == 4095);
	}

	/* Paused gating: GETISPACE/GETOSPACE/GETODELAY/poll/IO all block cleanly. */
	pthread_mutex_lock(&st.audio_mtx);
	st.paused = true;
	bthfpd_ring_push(&st.rx_ring, tmp, 120);
	pthread_mutex_unlock(&st.audio_mtx);
	assert(m->cm_poll(&dev, 0, CUSE_POLL_READ | CUSE_POLL_WRITE) ==
	    CUSE_POLL_NONE);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETISPACE, &bi) ==
	    CUSE_ERR_NONE && bi.bytes == 0);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETOSPACE, &bi) ==
	    CUSE_ERR_NONE && bi.bytes == 0);
	assert(m->cm_ioctl(&dev, 0, SNDCTL_DSP_GETODELAY, &delay) ==
	    CUSE_ERR_NONE && delay == 0);

	assert(m->cm_close(&dev, 0) == CUSE_ERR_NONE);
	fini_state(&st);
}

static void
test_mixer_and_volume_scaling(void)
{
	const struct cuse_methods *m = bthfpd_audio_cuse_methods();
	const struct cuse_methods *mm = bthfpd_mixer_cuse_methods();
	struct bthfpd_state st;
	struct cuse_dev dsp_dev, mix_dev;
	mixer_info mi;
	int16_t pcm[4];
	int16_t rx_in[256], rx_out[256];
	int arg;

	/* Volume parsing & clamping helpers. */
	assert(bthfpd_oss_vol_to_pct(-5) == 0);
	assert(bthfpd_oss_vol_to_pct(0) == 0);
	assert(bthfpd_oss_vol_to_pct(42) == 42);
	assert(bthfpd_oss_vol_to_pct((80 << 8) | 60) == 70);
	assert(bthfpd_oss_vol_to_pct((120 << 8) | 110) == 100);

	/* Play volume scaling (quadratic). */
	pcm[0] = 10000;
	pcm[1] = -20000;
	bthfpd_apply_play_volume(pcm, 2, 100);
	assert(pcm[0] == 10000 && pcm[1] == -20000);
	bthfpd_apply_play_volume(pcm, 2, 50);
	assert(pcm[0] == 2500 && pcm[1] == -5000);
	bthfpd_apply_play_volume(pcm, 2, 0);
	assert(pcm[0] == 0 && pcm[1] == 0);

	/* Rec volume scaling (linear). */
	pcm[0] = 10000;
	pcm[1] = -20000;
	bthfpd_apply_rec_volume(pcm, 2, 100);
	assert(pcm[0] == 10000 && pcm[1] == -20000);
	bthfpd_apply_rec_volume(pcm, 2, 50);
	assert(pcm[0] == 5000 && pcm[1] == -10000);
	bthfpd_apply_rec_volume(pcm, 2, 0);
	assert(pcm[0] == 0 && pcm[1] == 0);

	/* Standalone mixer CUSE device + DSP volume ioctls + RX scaling on read. */
	init_state(&st, HFP_CODEC_MSBC);
	memset(&dsp_dev, 0, sizeof(dsp_dev));
	dsp_dev.priv0 = &st;
	setup_pulse_client(m, &dsp_dev, 16000, 1, 9);

	memset(&mix_dev, 0, sizeof(mix_dev));
	mix_dev.priv0 = &st;
	assert(mm->cm_open(&mix_dev, 0) == CUSE_ERR_NONE);

	arg = 0;
	assert(mm->cm_ioctl(&mix_dev, 0, SOUND_MIXER_READ_DEVMASK, &arg) ==
	    CUSE_ERR_NONE);
	assert((arg & (SOUND_MASK_PCM | SOUND_MASK_MIC)) ==
	    (SOUND_MASK_PCM | SOUND_MASK_MIC));
	assert(mm->cm_ioctl(&mix_dev, 0, SOUND_MIXER_READ_RECMASK, &arg) ==
	    CUSE_ERR_NONE);
	assert(arg == SOUND_MASK_MIC);

	arg = (60 << 8) | 60;
	assert(mm->cm_ioctl(&mix_dev, 0, SOUND_MIXER_WRITE_PCM, &arg) ==
	    CUSE_ERR_NONE);
	assert(arg == ((60 << 8) | 60));
	assert(atomic_load(&st.play_vol_pct) == 60);

	arg = 0;
	assert(m->cm_ioctl(&dsp_dev, 0, SNDCTL_DSP_GETPLAYVOL, &arg) ==
	    CUSE_ERR_NONE);
	assert(arg == ((60 << 8) | 60));

	arg = (50 << 8) | 50;
	assert(mm->cm_ioctl(&mix_dev, 0, SOUND_MIXER_WRITE_MIC, &arg) ==
	    CUSE_ERR_NONE);
	assert(atomic_load(&st.rec_vol_pct) == 50);

	arg = 0;
	assert(mm->cm_ioctl(&mix_dev, 0, SOUND_MIXER_READ_IGAIN, &arg) ==
	    CUSE_ERR_NONE);
	assert(arg == ((50 << 8) | 50));

	memset(&mi, 0, sizeof(mi));
	assert(mm->cm_ioctl(&mix_dev, 0, SOUND_MIXER_INFO, &mi) ==
	    CUSE_ERR_NONE);
	assert(strcmp(mi.id, "BTHFPD") == 0);
	assert(mi.modify_counter == 2);

	/* Verify cuse_read_cb applies rec_vol_pct (50% then 0% mute). */
	for (int i = 0; i < 256; i++)
		rx_in[i] = 1000;
	bthfpd_audio_push_rx(&st, rx_in, 256);
	assert(m->cm_read(&dsp_dev, CUSE_FFLAG_NONBLOCK, rx_out, 512) == 512);
	assert(rx_out[0] == 500 && rx_out[255] == 500);

	arg = 0;
	assert(mm->cm_ioctl(&mix_dev, 0, SOUND_MIXER_WRITE_MIC, &arg) ==
	    CUSE_ERR_NONE);
	bthfpd_audio_push_rx(&st, rx_in, 256);
	assert(m->cm_read(&dsp_dev, CUSE_FFLAG_NONBLOCK, rx_out, 512) == 512);
	assert(rx_out[0] == 0 && rx_out[255] == 0);

	assert(mm->cm_close(&mix_dev, 0) == CUSE_ERR_NONE);
	assert(m->cm_close(&dsp_dev, 0) == CUSE_ERR_NONE);
	fini_state(&st);
}

int
main(void)
{

	test_rx_poll_and_spin_prevention();
	test_rate_mismatch_scaling();
	test_tx_watermarks_and_wakeups();
	test_mixer_and_volume_scaling();
	puts("test_audio_cuse: PASS");
	return (0);
}
