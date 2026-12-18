/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/callout.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/poll.h>
#include <sys/selinfo.h>
#include <sys/uio.h>

#include <dev/evdev/evdev.h>
#include <dev/evdev/input.h>
#include <dev/ir/ir.h>
#include <dev/ir/ir_decode.h>

#define	IR_GAP_US		12500
#define	IR_GAP_MIN_US		5000
#define	IR_GAP_MAX_US		500000
#define	IR_KEYUP_MS		250
#define	IR_MAP_MAX		512
#define	IR_RING_RAW		1024
#define	IR_RING_SCAN		64

static MALLOC_DEFINE(M_IR, "ir", "consumer infrared");

static struct unrhdr *ir_units;

struct ir_ring {
	int			head;
	int			count;
};

struct ir_dev {
	device_t		dev;
	struct ir_info		info;
	struct mtx		mtx;
	struct cdev		*cdev;
	struct evdev_dev	*evdev;
	struct callout		frame_co;
	struct callout		key_co;
	struct selinfo		sel;
	int			unit;
	bool			gone;
	bool			open;
	uint32_t		rec_mode;
	uint32_t		gap_us;

	struct ir_sample	frame[IR_FRAME_MAX];
	int			nframe;

	bool			key_down;
	uint16_t		key;
	enum rc_proto		proto;
	uint64_t		scancode;
	bool			toggle;

	struct ir_keymap_entry	map[IR_MAP_MAX];
	int			nmap;

	uint32_t		raw[IR_RING_RAW];
	struct ir_ring		raw_ring;
	struct lirc_scancode	scan[IR_RING_SCAN];
	struct ir_ring		scan_ring;
};

static d_open_t		ir_open;
static d_close_t	ir_close;
static d_read_t		ir_read;
static d_ioctl_t	ir_ioctl;
static d_poll_t		ir_poll;

static struct cdevsw ir_cdevsw = {
	.d_version =	D_VERSION,
	.d_open =	ir_open,
	.d_close =	ir_close,
	.d_read =	ir_read,
	.d_ioctl =	ir_ioctl,
	.d_poll =	ir_poll,
	.d_name =	"lirc",
};

static void
ir_wakeup(struct ir_dev *ir)
{

	wakeup(ir);
	selwakeup(&ir->sel);
}

static int
ir_ring_push(struct ir_ring *rg, int size)
{

	if (rg->count == size) {
		rg->head = (rg->head + 1) % size;
		rg->count--;
	}
	return ((rg->head + rg->count++) % size);
}

static int
ir_ring_at(const struct ir_ring *rg, int size, int i)
{

	return ((rg->head + i) % size);
}

static void
ir_ring_drop(struct ir_ring *rg, int size, int n)
{

	rg->head = (rg->head + n) % size;
	rg->count -= n;
}

static void
ir_push_raw(struct ir_dev *ir, uint32_t v)
{

	mtx_assert(&ir->mtx, MA_OWNED);
	if (!ir->open || ir->rec_mode != LIRC_MODE_MODE2)
		return;
	ir->raw[ir_ring_push(&ir->raw_ring, IR_RING_RAW)] = v;
	ir_wakeup(ir);
}

static void
ir_push_scan(struct ir_dev *ir, uint16_t flags)
{
	struct lirc_scancode *sc;

	mtx_assert(&ir->mtx, MA_OWNED);
	if (!ir->open || ir->rec_mode != LIRC_MODE_SCANCODE)
		return;
	sc = &ir->scan[ir_ring_push(&ir->scan_ring, IR_RING_SCAN)];
	*sc = (struct lirc_scancode) { .timestamp = sbttons(sbinuptime()),
	    .flags = flags, .rc_proto = ir->proto, .keycode = ir->key,
	    .scancode = ir->scancode };
	ir_wakeup(ir);
}

static int
ir_map_find(struct ir_dev *ir, uint64_t scancode)
{

	for (int i = 0; i < ir->nmap; i++)
		if (ir->map[i].scancode == scancode)
			return (i);
	return (-1);
}

static int
ir_map_insert(struct ir_dev *ir, uint64_t scancode, uint16_t key)
{
	int i;

	if ((i = ir_map_find(ir, scancode)) < 0) {
		if (ir->nmap == IR_MAP_MAX)
			return (ENOSPC);
		i = ir->nmap++;
	}
	ir->map[i] = (struct ir_keymap_entry){ .scancode = scancode,
	    .key = key };
	return (0);
}

static int
ir_map_load(struct ir_dev *ir, const struct ir_keymap *km)
{
	int error;

	if (km->parent != NULL && (error = ir_map_load(ir, km->parent)) != 0)
		return (error);
	for (int k = 0; k < km->nkeys; k++) {
		error = ir_map_insert(ir, km->keys[k].scancode,
		    km->keys[k].key);
		if (error != 0)
			return (error);
	}
	return (0);
}

static void
ir_key_release(struct ir_dev *ir)
{

	mtx_assert(&ir->mtx, MA_OWNED);
	if (!ir->key_down)
		return;
	ir->key_down = false;
	callout_stop(&ir->key_co);
	if (ir->key != KEY_RESERVED) {
		evdev_push_key(ir->evdev, ir->key, 0);
		evdev_sync(ir->evdev);
	}
}

static void
ir_key_timeout(void *arg)
{

	ir_key_release(arg);
}

static void
ir_key_hold(struct ir_dev *ir)
{

	callout_reset_sbt(&ir->key_co, IR_KEYUP_MS * SBT_1MS, 0,
	    ir_key_timeout, ir, 0);
}

static void
ir_key_repeat(struct ir_dev *ir)
{

	mtx_assert(&ir->mtx, MA_OWNED);
	if (!ir->key_down)
		return;
	ir_key_hold(ir);
	ir_push_scan(ir, LIRC_SCANCODE_FLAG_REPEAT);
}

static void
ir_key_event(struct ir_dev *ir, enum rc_proto proto, uint64_t scancode,
    bool toggle)
{
	int i;

	mtx_assert(&ir->mtx, MA_OWNED);
	if (ir->key_down && ir->proto == proto && ir->scancode == scancode &&
	    ir->toggle == toggle) {
		ir_key_hold(ir);
		ir_push_scan(ir, LIRC_SCANCODE_FLAG_REPEAT |
		    (toggle ? LIRC_SCANCODE_FLAG_TOGGLE : 0));
		return;
	}
	ir_key_release(ir);
	i = ir_map_find(ir, scancode);
	ir->key = i < 0 ? KEY_RESERVED : ir->map[i].key;
	ir->proto = proto;
	ir->scancode = scancode;
	ir->toggle = toggle;
	ir->key_down = true;
	evdev_push_msc(ir->evdev, MSC_SCAN, (int32_t)scancode);
	if (ir->key != KEY_RESERVED)
		evdev_push_key(ir->evdev, ir->key, 1);
	evdev_sync(ir->evdev);
	ir_key_hold(ir);
	ir_push_scan(ir, toggle ? LIRC_SCANCODE_FLAG_TOGGLE : 0);
}

static void
ir_frame_end(struct ir_dev *ir)
{
	struct ir_result r;
	int n = ir->nframe;

	mtx_assert(&ir->mtx, MA_OWNED);
	callout_stop(&ir->frame_co);
	if (n == 0)
		return;
	ir->nframe = 0;
	ir_push_raw(ir, (ir->frame[n - 1].pulse ? LIRC_MODE2_PULSE :
	    LIRC_MODE2_SPACE) | MIN(ir->frame[n - 1].us, LIRC_VALUE_MASK));
	ir_push_raw(ir, LIRC_TIMEOUT(ir->gap_us));
	if (!ir_decode(ir->frame, n, &r))
		return;
	if (r.repeat) {
		ir_key_repeat(ir);
		return;
	}
	ir_key_event(ir, r.proto, r.scancode, r.toggle);
}

static void
ir_frame_timeout(void *arg)
{

	ir_frame_end(arg);
}

void
ir_raw(struct ir_dev *ir, bool pulse, uint32_t us)
{
	struct ir_sample *last;

	mtx_lock(&ir->mtx);
	if (ir->nframe == 0 && !pulse) {
		mtx_unlock(&ir->mtx);
		return;
	}
	if (!pulse && us >= ir->gap_us) {
		ir_frame_end(ir);
		mtx_unlock(&ir->mtx);
		return;
	}
	last = ir->nframe > 0 ? &ir->frame[ir->nframe - 1] : NULL;
	if (last != NULL && last->pulse == pulse)
		last->us += us;
	else if (ir->nframe == IR_FRAME_MAX)
		ir->nframe = 0;
	else {
		if (last != NULL)
			ir_push_raw(ir, (last->pulse ? LIRC_MODE2_PULSE :
			    LIRC_MODE2_SPACE) | MIN(last->us, LIRC_VALUE_MASK));
		ir->frame[ir->nframe++] = (struct ir_sample) { .us = us,
		    .pulse = pulse };
	}
	callout_reset_sbt(&ir->frame_co, ir->gap_us * SBT_1US, 0,
	    ir_frame_timeout, ir, 0);
	mtx_unlock(&ir->mtx);
}

void
ir_raw_end(struct ir_dev *ir)
{

	mtx_lock(&ir->mtx);
	ir_frame_end(ir);
	mtx_unlock(&ir->mtx);
}

void
ir_scancode(struct ir_dev *ir, enum rc_proto proto, uint64_t scancode,
    bool toggle)
{

	mtx_lock(&ir->mtx);
	ir_key_event(ir, proto, scancode, toggle);
	mtx_unlock(&ir->mtx);
}

void
ir_repeat(struct ir_dev *ir)
{

	mtx_lock(&ir->mtx);
	ir_key_repeat(ir);
	mtx_unlock(&ir->mtx);
}

static uint64_t
ir_ke_scancode(const struct input_keymap_entry *ke)
{
	uint64_t v = 0;

	memcpy(&v, ke->scancode, MIN(ke->len, sizeof(v)));
	return (v);
}

static void
ir_ke_fill(struct input_keymap_entry *ke, int i,
    const struct ir_keymap_entry *e)
{

	ke->index = i;
	ke->keycode = e->key;
	ke->len = sizeof(e->scancode);
	memcpy(ke->scancode, &e->scancode, sizeof(e->scancode));
}

static void
ir_get_keycode(struct evdev_dev *evdev, struct input_keymap_entry *ke)
{
	struct ir_dev *ir = evdev_get_softc(evdev);
	int i;

	mtx_lock(&ir->mtx);
	i = (ke->flags & INPUT_KEYMAP_BY_INDEX) != 0 ? ke->index :
	    ir_map_find(ir, ir_ke_scancode(ke));
	if (i >= 0 && i < ir->nmap)
		ir_ke_fill(ke, i, &ir->map[i]);
	else {
		ke->keycode = KEY_RESERVED;
		ke->len = 0;
	}
	mtx_unlock(&ir->mtx);
}

static void
ir_set_keycode(struct evdev_dev *evdev, struct input_keymap_entry *ke)
{
	struct ir_dev *ir = evdev_get_softc(evdev);
	uint64_t sc;
	int error = 0, i;

	mtx_lock(&ir->mtx);
	if ((ke->flags & INPUT_KEYMAP_BY_INDEX) != 0) {
		i = ke->index < ir->nmap ? ke->index : -1;
		sc = i >= 0 ? ir->map[i].scancode : 0;
	} else {
		sc = ir_ke_scancode(ke);
		i = ir_map_find(ir, sc);
	}
	if (ke->keycode == KEY_RESERVED || ke->keycode > KEY_MAX) {
		if (i >= 0) {
			ir->map[i] = ir->map[--ir->nmap];
			if (ir->key_down && ir->scancode == sc)
				ir_key_release(ir);
		}
	} else if (i >= 0 || (ke->flags & INPUT_KEYMAP_BY_INDEX) == 0)
		error = ir_map_insert(ir, sc, ke->keycode);
	mtx_unlock(&ir->mtx);
	if (error != 0)
		device_printf(ir->dev,
		    "keymap full, scancode %#jx not mapped\n", (uintmax_t)sc);
}

static const struct evdev_methods ir_evdev_methods = {
	.ev_get_keycode = ir_get_keycode,
	.ev_set_keycode = ir_set_keycode,
};

static int
ir_open(struct cdev *cdev, int flags, int fmt, struct thread *td)
{
	struct ir_dev *ir = cdev->si_drv1;
	int error = 0;

	mtx_lock(&ir->mtx);
	if (ir->gone)
		error = ENXIO;
	else if (ir->open)
		error = EBUSY;
	else {
		ir->open = true;
		ir->rec_mode = (ir->info.caps & IR_CAP_RAW) != 0 ?
		    LIRC_MODE_MODE2 : LIRC_MODE_SCANCODE;
		ir->raw_ring.count = ir->scan_ring.count = 0;
	}
	mtx_unlock(&ir->mtx);
	return (error);
}

static int
ir_close(struct cdev *cdev, int flags, int fmt, struct thread *td)
{
	struct ir_dev *ir = cdev->si_drv1;

	mtx_lock(&ir->mtx);
	ir->open = false;
	mtx_unlock(&ir->mtx);
	return (0);
}

static int
ir_read(struct cdev *cdev, struct uio *uio, int ioflag)
{
	struct ir_dev *ir = cdev->si_drv1;
	union {
		uint32_t		raw[64];
		struct lirc_scancode	scan[8];
	} buf;
	size_t rec, n, len;
	int error;

	mtx_lock(&ir->mtx);
	rec = ir->rec_mode == LIRC_MODE_MODE2 ? sizeof(uint32_t) :
	    sizeof(struct lirc_scancode);
	if (uio->uio_resid < rec || uio->uio_resid % rec != 0) {
		error = EINVAL;
		goto out;
	}
	for (;;) {
		if (ir->gone) {
			error = ENXIO;
			goto out;
		}
		if ((rec == sizeof(uint32_t) ? ir->raw_ring.count :
		    ir->scan_ring.count) != 0)
			break;
		if ((ioflag & O_NONBLOCK) != 0) {
			error = EWOULDBLOCK;
			goto out;
		}
		if ((error = mtx_sleep(ir, &ir->mtx, PCATCH, "irread", 0)) != 0)
			goto out;
	}
	n = MIN(uio->uio_resid / rec, sizeof(buf) / rec);
	if (rec == sizeof(uint32_t)) {
		n = MIN(n, (size_t)ir->raw_ring.count);
		for (size_t i = 0; i < n; i++)
			buf.raw[i] = ir->raw[ir_ring_at(&ir->raw_ring,
			    IR_RING_RAW, i)];
		ir_ring_drop(&ir->raw_ring, IR_RING_RAW, n);
	} else {
		n = MIN(n, (size_t)ir->scan_ring.count);
		for (size_t i = 0; i < n; i++)
			buf.scan[i] = ir->scan[ir_ring_at(&ir->scan_ring,
			    IR_RING_SCAN, i)];
		ir_ring_drop(&ir->scan_ring, IR_RING_SCAN, n);
	}
	mtx_unlock(&ir->mtx);
	len = n * rec;
	return (uiomove(&buf, len, uio));
out:
	mtx_unlock(&ir->mtx);
	return (error);
}

static int
ir_ioctl(struct cdev *cdev, u_long cmd, caddr_t data, int fflag,
    struct thread *td)
{
	struct ir_dev *ir = cdev->si_drv1;
	uint32_t *v = (uint32_t *)data;
	bool raw = (ir->info.caps & IR_CAP_RAW) != 0;
	int error = 0;

	mtx_lock(&ir->mtx);
	switch (cmd) {
	case LIRC_GET_FEATURES:
		*v = LIRC_CAN_REC_SCANCODE;
		if (raw)
			*v |= LIRC_CAN_REC_MODE2 | LIRC_CAN_SET_REC_TIMEOUT |
			    (ir->info.resolution_us != 0 ?
			    LIRC_CAN_GET_REC_RESOLUTION : 0);
		break;
	case LIRC_GET_REC_MODE:
		*v = ir->rec_mode;
		break;
	case LIRC_SET_REC_MODE:
		if (*v != LIRC_MODE_SCANCODE &&
		    (*v != LIRC_MODE_MODE2 || !raw)) {
			error = EINVAL;
			break;
		}
		ir->rec_mode = *v;
		ir->raw_ring.count = ir->scan_ring.count = 0;
		break;
	case LIRC_GET_REC_RESOLUTION:
		if (!raw || ir->info.resolution_us == 0)
			error = ENOTTY;
		else
			*v = ir->info.resolution_us;
		break;
	case LIRC_GET_REC_TIMEOUT:
		*v = ir->gap_us;
		break;
	case LIRC_GET_MIN_TIMEOUT:
		*v = IR_GAP_MIN_US;
		break;
	case LIRC_GET_MAX_TIMEOUT:
		*v = IR_GAP_MAX_US;
		break;
	case LIRC_SET_REC_TIMEOUT:
		if (!raw || *v < IR_GAP_MIN_US || *v > IR_GAP_MAX_US)
			error = EINVAL;
		else
			ir->gap_us = *v;
		break;
	case LIRC_SET_REC_TIMEOUT_REPORTS:
		break;
	default:
		error = ENOTTY;
		break;
	}
	mtx_unlock(&ir->mtx);
	return (error);
}

static int
ir_poll(struct cdev *cdev, int events, struct thread *td)
{
	struct ir_dev *ir = cdev->si_drv1;
	int revents = 0;

	mtx_lock(&ir->mtx);
	if (ir->gone)
		revents = POLLHUP;
	else if ((events & (POLLIN | POLLRDNORM)) != 0) {
		if ((ir->rec_mode == LIRC_MODE_MODE2 ? ir->raw_ring.count :
		    ir->scan_ring.count) != 0)
			revents = events & (POLLIN | POLLRDNORM);
		else
			selrecord(td, &ir->sel);
	}
	mtx_unlock(&ir->mtx);
	return (revents);
}

int
ir_register(device_t dev, const struct ir_info *info, struct ir_dev **irp)
{
	static const struct ir_keymap empty = { .name = "empty" };
	const struct ir_keymap *km;
	struct make_dev_args args;
	struct ir_dev *ir;
	int error;

	ir = malloc(sizeof(*ir), M_IR, M_WAITOK | M_ZERO);
	ir->dev = dev;
	ir->info = *info;
	ir->gap_us = IR_GAP_US;
	mtx_init(&ir->mtx, "ir", NULL, MTX_DEF);
	callout_init_mtx(&ir->frame_co, &ir->mtx, 0);
	callout_init_mtx(&ir->key_co, &ir->mtx, 0);

	ir->evdev = evdev_alloc();
	km = info->keymap != NULL ? info->keymap : &empty;
	if ((error = ir_map_load(ir, km)) != 0) {
		device_printf(dev, "keymap %s exceeds %d entries\n", km->name,
		    IR_MAP_MAX);
		goto fail;
	}

	evdev_set_name(ir->evdev, device_get_desc(dev));
	evdev_set_phys(ir->evdev, device_get_nameunit(dev));
	evdev_set_id(ir->evdev, info->bustype, info->vendor, info->product, 0);
	evdev_set_methods(ir->evdev, ir, &ir_evdev_methods);
	evdev_support_event(ir->evdev, EV_SYN);
	evdev_support_event(ir->evdev, EV_KEY);
	evdev_support_event(ir->evdev, EV_MSC);
	evdev_support_event(ir->evdev, EV_REP);
	evdev_support_msc(ir->evdev, MSC_SCAN);
	evdev_support_all_known_keys(ir->evdev);
	evdev_set_flag(ir->evdev, EVDEV_FLAG_SOFTREPEAT);
	if ((error = evdev_register_mtx(ir->evdev, &ir->mtx)) != 0)
		goto fail;

	ir->unit = alloc_unr(ir_units);
	make_dev_args_init(&args);
	args.mda_devsw = &ir_cdevsw;
	args.mda_uid = UID_ROOT;
	args.mda_gid = GID_WHEEL;
	args.mda_mode = 0600;
	args.mda_si_drv1 = ir;
	if ((error = make_dev_s(&args, &ir->cdev, "lirc%d", ir->unit)) != 0) {
		free_unr(ir_units, ir->unit);
		goto fail;
	}
	device_printf(dev, "lirc%d, keymap %s\n", ir->unit, km->name);
	*irp = ir;
	return (0);
fail:
	evdev_free(ir->evdev);
	mtx_destroy(&ir->mtx);
	free(ir, M_IR);
	return (error);
}

void
ir_unregister(struct ir_dev *ir)
{

	mtx_lock(&ir->mtx);
	ir->gone = true;
	ir_key_release(ir);
	ir_wakeup(ir);
	mtx_unlock(&ir->mtx);
	destroy_dev(ir->cdev);
	free_unr(ir_units, ir->unit);
	callout_drain(&ir->frame_co);
	callout_drain(&ir->key_co);
	evdev_free(ir->evdev);
	seldrain(&ir->sel);
	mtx_destroy(&ir->mtx);
	free(ir, M_IR);
}

static int
ir_modevent(module_t mod, int what, void *arg)
{

	switch (what) {
	case MOD_LOAD:
		ir_units = new_unrhdr(0, INT_MAX, NULL);
		return (0);
	case MOD_UNLOAD:
		delete_unrhdr(ir_units);
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t ir_mod = { "ir", ir_modevent, NULL };
DECLARE_MODULE(ir, ir_mod, SI_SUB_DRIVERS, SI_ORDER_FIRST);
MODULE_VERSION(ir, 1);
MODULE_DEPEND(ir, evdev, 1, 1, 1);
