/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/cdefs.h>
#include <sys/param.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/module.h>
#include <sys/sbuf.h>

#include <contrib/dev/acpica/include/acpi.h>

#include <dev/acpica/acpivar.h>

#define	ACPI_FAN_INVALID_VALUE	0xffffffff

struct acpi_fan_package {
	uint32_t control;
	uint32_t trip_point;
	uint32_t speed;
	uint32_t noise_level;
	uint32_t power;
};

struct acpi_fan_param {
	struct acpi_fan_package *pkgs;
	int cnts;
};

struct acpi_fan_softc {
	device_t dev;
	int (*set_level)(struct acpi_fan_softc *sc, uint32_t val);
	uint32_t cached_level;
	bool fine_grained;
	uint32_t step;
	struct acpi_fan_param pkg;
	struct mtx mtx;
};

static int
acpi_fan_set(struct acpi_fan_softc *sc, uint32_t val)
{
	ACPI_OBJECT_LIST arglist;
	ACPI_OBJECT arg;

	arglist.Count = 1;
	arglist.Pointer = &arg;
	arg.Type = ACPI_TYPE_INTEGER;
	arg.Integer.Value = val;
	if (ACPI_FAILURE(AcpiEvaluateObject(acpi_get_handle(sc->dev), "_FSL",
	    &arglist, NULL)))
		return (ENXIO);
	return (0);
}

static int
acpi_fan_set_fine_grained(struct acpi_fan_softc *sc, uint32_t val)
{
	if (val > 100)
		return (EINVAL);
	if (sc->step != 0)
		val = rounddown(val, sc->step);
	return (acpi_fan_set(sc, val));
}

static int
acpi_fan_set_level(struct acpi_fan_softc *sc, uint32_t val)
{
	struct acpi_fan_package *pkg;
	int i, n;

	pkg = sc->pkg.pkgs;
	for (i = 0, n = sc->pkg.cnts; i < n; i++) {
		if (pkg[i].control == val)
			break;
	}
	if (i == sc->pkg.cnts)
		return (EINVAL);
	return (acpi_fan_set(sc, val));
}

static int
acpi_fan_get_status(const device_t dev, uint32_t *ctrl, uint32_t *speed)
{
	ACPI_HANDLE handle;
	ACPI_BUFFER buffer;
	ACPI_OBJECT *obj;
	int err = 0;

	handle = acpi_get_handle(dev);
	buffer.Length = ACPI_ALLOCATE_BUFFER;
	buffer.Pointer = NULL;
	if (ACPI_FAILURE(AcpiEvaluateObject(handle, "_FST", NULL, &buffer)))
		return (ENXIO);
	obj = buffer.Pointer;
	if (!ACPI_PKG_VALID(obj, 3)) {
		err = EINVAL;
		goto end;
	}
	if (ctrl && (err = acpi_PkgInt32(obj, 1, ctrl)) != 0)
		goto end;
	if (speed)
		err = acpi_PkgInt32(obj, 2, speed);
end:
	AcpiOsFree(buffer.Pointer);
	return (err);
}

static int
sysctl_show_fan_status(SYSCTL_HANDLER_ARGS)
{
	const device_t dev = arg1;
	struct sbuf sbs, *sb;
	uint32_t control, speed;
	int err;

	if ((err = acpi_fan_get_status(dev, &control, &speed)) != 0)
		return (err);
	sb = sbuf_new_for_sysctl(&sbs, NULL, 0, req);
	sbuf_printf(sb, "Control Level: %u, Speed: %u RPM", control, speed);
	err = sbuf_finish(sb);
	sbuf_delete(sb);
	return (err);
}

static int
sysctl_list_fan_levels(SYSCTL_HANDLER_ARGS)
{
	const device_t dev = arg1;
	struct acpi_fan_softc *sc = device_get_softc(dev);
	struct acpi_fan_package *pkg;
	struct sbuf sbs, *sb;
	int err, i, n;

	sb = sbuf_new_for_sysctl(&sbs, NULL, 0, req);
	for (i = 0, n = sc->pkg.cnts; i < n; i++) {
		pkg = &sc->pkg.pkgs[i];
		sbuf_printf(sb,
		    "Ctrl: %u, TripPoint: %u, Speed: %u, NoiseLevel: %u, Power: %u\n",
		    pkg->control, pkg->trip_point, pkg->speed, pkg->noise_level,
		    pkg->power);
	}
	err = sbuf_finish(sb);
	sbuf_delete(sb);
	return (err);
}

static int
sysctl_set_fan_level(SYSCTL_HANDLER_ARGS)
{
	const device_t dev = arg1;
	struct acpi_fan_softc *sc = device_get_softc(dev);
	int err;
	uint32_t val;

	mtx_lock(&sc->mtx);
	val = sc->cached_level;
	mtx_unlock(&sc->mtx);
	err = sysctl_handle_int(oidp, &val, 0, req);
	if (err)
		return (err);
	mtx_lock(&sc->mtx);
	if (val == sc->cached_level) {
		mtx_unlock(&sc->mtx);
		return (0);
	}
	mtx_unlock(&sc->mtx);
	err = sc->set_level(sc, val);
	if (err)
		return (err);
	mtx_lock(&sc->mtx);
	sc->cached_level = val;
	mtx_unlock(&sc->mtx);
	return (0);
}

static int
acpi_fan_probe(device_t dev)
{
	static char *fan_ids[] = { "PNP0C0B", "INT3404", NULL };
	ACPI_STATUS status;
	int res;

	if (acpi_disabled("fan"))
		return (ENXIO);
	res = ACPI_ID_PROBE(device_get_parent(dev), dev, fan_ids, NULL);
	if (res > 0)
		return (ENXIO);
	status = AcpiEvaluateObject(acpi_get_handle(dev), "_FIF", NULL, NULL);
	if (ACPI_FAILURE(status))
		return (ENXIO);
	device_set_desc(dev, "ACPI Fan");
	return (res);
}

static int
acpi_fan_parse_fps(ACPI_HANDLE handle, struct acpi_fan_softc *sc)
{
	ACPI_BUFFER buf;
	ACPI_OBJECT *pkg_obj, *obj;
	int idx, cnt, err = 0;

	buf.Pointer = NULL;
	buf.Length = ACPI_ALLOCATE_BUFFER;
	if (ACPI_FAILURE(AcpiEvaluateObject(handle, "_FPS", NULL, &buf)))
		return (ENXIO);
	/* The first element of the package is the revision. */
	pkg_obj = buf.Pointer;
	if (!ACPI_PKG_VALID(pkg_obj, 1)) {
		err = EINVAL;
		goto end;
	}
	cnt = pkg_obj->Package.Count - 1;
	if (cnt == 0)
		goto end;
	sc->pkg.pkgs = malloc(cnt * sizeof(struct acpi_fan_package), M_DEVBUF,
	    M_WAITOK | M_ZERO);
	for (idx = 0; idx < cnt; idx++) {
		/* Skip over the revision. */
		obj = &pkg_obj->Package.Elements[idx + 1];
		if (!ACPI_PKG_VALID(obj, 5)) {
			err = EINVAL;
			goto fail;
		}
		if ((err = acpi_PkgInt32(obj, 0,
		    &sc->pkg.pkgs[idx].control)) != 0 ||
		    (err = acpi_PkgInt32(obj, 1,
		    &sc->pkg.pkgs[idx].trip_point)) != 0 ||
		    (err = acpi_PkgInt32(obj, 2,
		    &sc->pkg.pkgs[idx].speed)) != 0 ||
		    (err = acpi_PkgInt32(obj, 3,
		    &sc->pkg.pkgs[idx].noise_level)) != 0 ||
		    (err = acpi_PkgInt32(obj, 4,
		    &sc->pkg.pkgs[idx].power)) != 0)
			goto fail;
	}
	sc->pkg.cnts = cnt;
end:
	AcpiOsFree(buf.Pointer);
	return (err);
fail:
	free(sc->pkg.pkgs, M_DEVBUF);
	sc->pkg.pkgs = NULL;
	goto end;
}

static int
acpi_fan_attach(device_t dev)
{
	ACPI_HANDLE handle;
	ACPI_BUFFER buf;
	ACPI_OBJECT *obj;
	struct acpi_fan_softc *sc;
	uint32_t val;
	int err;

	handle = acpi_get_handle(dev);
	sc = device_get_softc(dev);
	sc->dev = dev;
	mtx_init(&sc->mtx, "acpi_fan", NULL, MTX_DEF);
	buf.Pointer = NULL;
	buf.Length = ACPI_ALLOCATE_BUFFER;
	if (ACPI_FAILURE(AcpiEvaluateObject(handle, "_FIF", NULL, &buf))) {
		err = ENXIO;
		goto fail;
	}
	obj = buf.Pointer;

	if (!ACPI_PKG_VALID(obj, 4)) {
		err = ENXIO;
		goto fail;
	}
	if ((err = acpi_PkgInt32(obj, 1, &val)) != 0)
		goto fail;
	sc->fine_grained = val != 0;
	/* Fine grained control of the fan.  Read the step. */
	if (sc->fine_grained) {
		if ((err = acpi_PkgInt32(obj, 2, &val)) != 0)
			goto fail;
		sc->step = val;
		sc->set_level = &acpi_fan_set_fine_grained;
	} else
		sc->set_level = &acpi_fan_set_level;
	AcpiOsFree(buf.Pointer);
	buf.Pointer = NULL;

	if (acpi_fan_parse_fps(handle, sc) != 0)
		device_printf(dev, "Unable to parse _FPS object\n");
	if (acpi_fan_get_status(dev, &sc->cached_level, NULL) != 0) {
		device_printf(dev, "Failed to get _FST object\n");
		sc->cached_level = ACPI_FAN_INVALID_VALUE;
	}
	if (sc->fine_grained) {
		SYSCTL_ADD_UINT(device_get_sysctl_ctx(dev),
		    SYSCTL_CHILDREN(device_get_sysctl_tree(dev)), OID_AUTO,
		    "steps", CTLFLAG_RD | CTLFLAG_MPSAFE, &sc->step, 0,
		    "Steps for fine grained control");
	} else {
		SYSCTL_ADD_PROC(device_get_sysctl_ctx(dev),
		    SYSCTL_CHILDREN(device_get_sysctl_tree(dev)), OID_AUTO,
		    "levels", CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, dev,
		    0, sysctl_list_fan_levels, "A",
		    "List all available speeds");
	}
	SYSCTL_ADD_PROC(device_get_sysctl_ctx(dev),
	    SYSCTL_CHILDREN(device_get_sysctl_tree(dev)), OID_AUTO, "status",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, dev, 0,
	    sysctl_show_fan_status, "A", "Show fan's status");
	SYSCTL_ADD_PROC(device_get_sysctl_ctx(dev),
	    SYSCTL_CHILDREN(device_get_sysctl_tree(dev)), OID_AUTO, "set_level",
	    CTLTYPE_UINT | CTLFLAG_RWTUN | CTLFLAG_MPSAFE, dev, 0,
	    sysctl_set_fan_level, "IU", "Set fan level");
	SYSCTL_ADD_BOOL(device_get_sysctl_ctx(dev),
	    SYSCTL_CHILDREN(device_get_sysctl_tree(dev)), OID_AUTO,
	    "fine_grained", CTLFLAG_RD | CTLFLAG_MPSAFE, &sc->fine_grained, 0,
	    "Whether the fan supports fine grained control");
	return (0);
fail:
	AcpiOsFree(buf.Pointer);
	mtx_destroy(&sc->mtx);
	return (err);
}

static int
acpi_fan_detach(device_t dev)
{
	struct acpi_fan_softc *sc = device_get_softc(dev);

	free(sc->pkg.pkgs, M_DEVBUF);
	mtx_destroy(&sc->mtx);
	return (0);
}

static int
acpi_fan_suspend(device_t dev)
{
	struct acpi_fan_softc *sc = device_get_softc(dev);
	uint32_t level;

	if (acpi_fan_get_status(dev, &level, NULL) == 0) {
		mtx_lock(&sc->mtx);
		sc->cached_level = level;
		mtx_unlock(&sc->mtx);
	}
	/*
	 * Stopping the fan is best effort: _FPS need not offer a control
	 * value of zero.  Never fail the suspend over it.
	 */
	(void)sc->set_level(sc, 0);
	return (0);
}

static int
acpi_fan_resume(device_t dev)
{
	struct acpi_fan_softc *sc = device_get_softc(dev);
	uint32_t level;

	mtx_lock(&sc->mtx);
	level = sc->cached_level;
	mtx_unlock(&sc->mtx);
	if (level == ACPI_FAN_INVALID_VALUE)
		return (0);
	(void)sc->set_level(sc, level);
	return (0);
}

static device_method_t acpi_fan_methods[] = {
	/* device interface */
	DEVMETHOD(device_probe, acpi_fan_probe),
	DEVMETHOD(device_attach, acpi_fan_attach),
	DEVMETHOD(device_detach, acpi_fan_detach),
	DEVMETHOD(device_suspend, acpi_fan_suspend),
	DEVMETHOD(device_resume, acpi_fan_resume),

	DEVMETHOD_END
};

static driver_t acpi_fan_driver = {
	"fan",
	acpi_fan_methods,
	sizeof(struct acpi_fan_softc),
};

DRIVER_MODULE(acpi_fan, acpi, acpi_fan_driver, 0, 0);
MODULE_DEPEND(acpi_fan, acpi, 1, 1, 1);
