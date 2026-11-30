#include <sys/cdefs.h>
__FBSDID("$FreeBSD$");

#include <sys/param.h>
#include <sys/endian.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/errno.h>
#include <net/ethernet.h>

#include "opt_global.h"
#include "bnxt.h"
#include "hsi_struct_def.h"
#include "bnxt_hwrm.h"
#include "bnxt_sriov.h"

#ifdef PCI_IOV

#include <net/if_vf_status.h>

static inline bool
bnxt_eth_addr_valid(const uint8_t *addr)
{
	return !ETHER_IS_MULTICAST(addr) &&
		!ETHER_IS_ZERO(addr);
}

static inline bool
bnxt_eth_addr_equal(const uint8_t *a, const uint8_t *b)
{
	return (memcmp(a, b, ETHER_ADDR_LEN) == 0);
}

static inline void
bnxt_eth_addr_copy(uint8_t *dst, const uint8_t *src)
{
	memcpy(dst, src, ETHER_ADDR_LEN);
}

static int
bnxt_set_vf_admin_mac(struct bnxt_softc *softc, struct bnxt_vf_info *vf,
		      const uint8_t *mac)
{
	struct hwrm_func_cfg_input req = {0};
	int rc;

	if (!BNXT_PF(softc))
		return (EOPNOTSUPP);

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_FUNC_CFG);

	req.fid = htole16(vf->fw_fid);
	req.enables = htole32(HWRM_FUNC_CFG_INPUT_ENABLES_DFLT_MAC_ADDR);
	memcpy(req.dflt_mac_addr, mac, ETHER_ADDR_LEN);

	BNXT_HWRM_LOCK(softc);
	rc = _hwrm_send_message(softc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(softc);

	return (rc);
}

static bool
bnxt_vf_parse_schema(struct bnxt_softc *softc, struct bnxt_vf_info *vf,
		     const nvlist_t *params)
{
	const void *mac;
	size_t maclen;

	memset(vf->mac_addr, 0, ETHER_ADDR_LEN);
	memset(vf->vf_mac_addr, 0, ETHER_ADDR_LEN);

	if (params == NULL)
		return (false);

	if (nvlist_exists(params, "mac-anti-spoof"))
		vf->spoofchk = nvlist_get_bool(params, "mac-anti-spoof");
	if (nvlist_exists(params, "trust"))
		vf->trusted = nvlist_get_bool(params, "trust");

	if (!nvlist_exists(params, "mac-addr"))
		return (false);

	mac = nvlist_get_binary(params, "mac-addr", &maclen);

	if (maclen != ETHER_ADDR_LEN)
		return (false);

	if (!bnxt_eth_addr_valid(mac))
		return (false);

	memcpy(vf->mac_addr, mac, ETHER_ADDR_LEN);
	return (true);
}

/* Add a Virtual Functions */
int
bnxt_iov_vf_add(if_ctx_t ctx, uint16_t vfnum, const nvlist_t *params)
{
	struct bnxt_softc *softc = iflib_get_softc(ctx);
	struct bnxt_vf_info *vf = &softc->pf.vf[vfnum];
	uint8_t admin_mac[ETHER_ADDR_LEN];
	bool has_admin_mac;
	int rc;

	BNXT_SRIOV_LOCK(softc);
	vf->fw_fid = softc->pf.first_vf_id + vfnum;
	vf->vfnum = vfnum;
	has_admin_mac = bnxt_vf_parse_schema(softc, vf, params);
	memcpy(admin_mac, vf->mac_addr, sizeof(admin_mac));
	BNXT_SRIOV_UNLOCK(softc);

	/*
	 * If the schema provided a valid admin MAC, program it into firmware.
	 */
	if (has_admin_mac) {
		rc = bnxt_set_vf_admin_mac(softc, vf, admin_mac);
		if (rc) {
			device_printf(softc->dev,
				      "vf%u: PF-assigned MAC programming failed (rc=%d), falling back to firmware/default MAC\n",
				      vfnum, rc);
			BNXT_SRIOV_LOCK(softc);
			memset(vf->mac_addr, 0, ETHER_ADDR_LEN);
			BNXT_SRIOV_UNLOCK(softc);
		}
	}

	(void)bnxt_set_vf_trust(softc, vfnum, vf->trusted);
	(void)bnxt_set_vf_spoofchk(softc, vfnum, vf->spoofchk);

	BNXT_SRIOV_LOCK(softc);
	if (softc->pf.num_vfs != 0 && vfnum < softc->pf.num_vfs)
		softc->pf.vf[vfnum].configured = true;
	BNXT_SRIOV_UNLOCK(softc);

	return 0;
}

int
bnxt_vf_status(if_ctx_t ctx, struct if_vf_status **statusp)
{
	struct bnxt_vf_status {
		u8 mac[ETHER_ADDR_LEN];
		u16 tx_queue_count;
		u16 rx_queue_count;
		bool mac_valid;
		bool configured;
		bool allow_set_mac;
		bool mac_anti_spoof;
		bool allow_promisc;
	} snapshot[BNXT_MAX_VFS];
	struct bnxt_softc *softc;
	struct bnxt_vf_info *vf;
	struct if_vf_info *info;
	struct if_vf_status *status;
	u16 num_vfs;
	int i;

	softc = iflib_get_softc(ctx);
	/* The iflib context lock serializes this with IOV init and uninit. */
	if (!BNXT_PF(softc) || !softc->pf.iov_attached)
		return (EOPNOTSUPP);
	if (softc->pf.num_vfs == 0) {
		status = if_vf_status_alloc(0);
		if (status == NULL)
			return (ENOMEM);
		*statusp = status;
		return (0);
	}
	BNXT_SRIOV_LOCK(softc);
	num_vfs = softc->pf.num_vfs;
	MPASS(num_vfs <= BNXT_MAX_VFS);
	memset(snapshot, 0, sizeof(snapshot));
	for (i = 0; i < num_vfs; i++) {
		vf = &softc->pf.vf[i];
		if (bnxt_eth_addr_valid(vf->vf_mac_addr)) {
			memcpy(snapshot[i].mac, vf->vf_mac_addr,
			    ETHER_ADDR_LEN);
			snapshot[i].mac_valid = true;
		} else if (bnxt_eth_addr_valid(vf->mac_addr)) {
			memcpy(snapshot[i].mac, vf->mac_addr, ETHER_ADDR_LEN);
			snapshot[i].mac_valid = true;
		}
		snapshot[i].tx_queue_count = vf->min_tx_rings;
		snapshot[i].rx_queue_count = vf->min_rx_rings;
		snapshot[i].configured = vf->configured;
		snapshot[i].allow_set_mac =
		    (vf->flags & BNXT_VF_TRUST) != 0 ||
		    !bnxt_eth_addr_valid(vf->mac_addr);
		snapshot[i].mac_anti_spoof =
		    (vf->flags & BNXT_VF_SPOOFCHK) != 0;
		snapshot[i].allow_promisc =
		    (vf->flags & BNXT_VF_TRUST) != 0;
	}
	BNXT_SRIOV_UNLOCK(softc);

	status = if_vf_status_alloc(num_vfs);
	if (status == NULL)
		return (ENOMEM);
	for (i = 0; i < num_vfs; i++) {
		info = &status->vfs[i];
		info->fields = IFVF_F_CONFIGURED | IFVF_F_ALLOW_SET_MAC |
		    IFVF_F_MAC_ANTI_SPOOF |
		    IFVF_F_ALLOW_PROMISC;
		info->index = i;
		info->configured = snapshot[i].configured;
		if (snapshot[i].mac_valid) {
			memcpy(info->mac, snapshot[i].mac, sizeof(info->mac));
			info->fields |= IFVF_F_MAC;
		}
		info->tx_queue_count = snapshot[i].tx_queue_count;
		info->rx_queue_count = snapshot[i].rx_queue_count;
		info->fields |= IFVF_F_NUM_TX_QUEUES |
		    IFVF_F_NUM_RX_QUEUES;
		info->allow_set_mac = snapshot[i].allow_set_mac;
		info->mac_anti_spoof = snapshot[i].mac_anti_spoof;
		info->allow_promisc = snapshot[i].allow_promisc;
	}
	*statusp = status;
	return (0);
}

/* Free driver-side VF resources (called after hwrm_vf_resc_free) */
void bnxt_free_vf_resources(struct bnxt_softc *softc)
{
	int i;

	softc->pf.active_vfs = 0;

	if (softc->pf.vf) {
		free(softc->pf.vf, M_DEVBUF);
		softc->pf.vf = NULL;
	}
	if (softc->pf.vf_event_bmap) {
		free(softc->pf.vf_event_bmap, M_DEVBUF);
		softc->pf.vf_event_bmap = NULL;
	}
	for (i = 0; i < softc->pf.hwrm_cmd_req_pages; i++) {
		if (softc->pf.hwrm_cmd_req_mem[i].idi_vaddr != NULL) {
			iflib_dma_free(&softc->pf.hwrm_cmd_req_mem[i]);
			softc->pf.hwrm_cmd_req_addr[i] = NULL;
			softc->pf.hwrm_cmd_req_dma_addr[i] = 0;
		}
	}
}

/* Free firmware-side VF resources */
int
bnxt_hwrm_func_vf_resource_free(struct bnxt_softc *softc, int num_vfs)
{
	int i, rc;
	int first_vf_id, last_vf_id;
	struct hwrm_func_vf_resc_free_input req;

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_FUNC_VF_RESC_FREE);

	first_vf_id = softc->pf.first_vf_id;
	last_vf_id = first_vf_id + num_vfs - 1;

	BNXT_HWRM_LOCK(softc);
	for (i = first_vf_id; i <= last_vf_id; i++) {
		req.vf_id = htole16(i);
		rc = _hwrm_send_message(softc, &req, sizeof(req));
		if (rc)
			break;
	}
	BNXT_HWRM_UNLOCK(softc);

	return rc;
}

/* Free all VF resources */
void bnxt_iov_uninit(if_ctx_t ctx)
{
	int rc;
	struct bnxt_softc *softc = iflib_get_softc(ctx);
	int num_vfs = softc->pf.num_vfs;

	if (!num_vfs)
		return;

	BNXT_SRIOV_LOCK(softc);
	softc->pf.num_vfs = 0;
	BNXT_SRIOV_UNLOCK(softc);

	rc = bnxt_hwrm_func_vf_resource_free(softc, num_vfs);
	if (rc)
		device_printf(softc->dev, "VF resource free HWRM failed: %d\n", rc);

	bnxt_destroy_trusted_vf_sysctls(softc);
	bnxt_free_vf_resources(softc);
	BNXT_SRIOV_LOCK_DESTROY(softc);
}

static inline int
bnxt_set_vf_resc_field(uint16_t *min_field, uint16_t *max_field,
		       uint16_t hw_max, uint16_t pf_alloc, int num_vfs)
{
	uint16_t val = 0;

	if (num_vfs <= 0)
		return (EINVAL);

	if (hw_max > pf_alloc)
		val = (hw_max - pf_alloc) / num_vfs;

	*min_field = *max_field = htole16(val);

	return 0;
}

static int bnxt_set_vf_params(struct bnxt_softc *softc, int vf_id)
{
	struct hwrm_func_cfg_input req = {0};
	struct bnxt_vf_info *vf;
	u32 flags;
	int rc;

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_FUNC_CFG);

	BNXT_SRIOV_LOCK(softc);
	vf = &softc->pf.vf[vf_id];
	req.fid = htole16(vf->fw_fid);

	if (bnxt_eth_addr_valid(vf->vf_mac_addr)) {
		req.enables |= htole32(
		    HWRM_FUNC_CFG_INPUT_ENABLES_DFLT_MAC_ADDR);
		memcpy(req.dflt_mac_addr, vf->vf_mac_addr, ETHER_ADDR_LEN);
	} else if (bnxt_eth_addr_valid(vf->mac_addr)) {
		req.enables |= htole32(
		    HWRM_FUNC_CFG_INPUT_ENABLES_DFLT_MAC_ADDR);
		memcpy(req.dflt_mac_addr, vf->mac_addr, ETHER_ADDR_LEN);
	}

	if (vf->vlan) {
		req.enables |= htole32(HWRM_FUNC_CFG_INPUT_ENABLES_DFLT_VLAN);
		req.dflt_vlan = htole16(vf->vlan);
	}

	flags = 0;
	if (softc->fw_cap & BNXT_FW_CAP_TRUSTED_VF) {
		flags |= vf->flags & BNXT_VF_TRUST ?
		    HWRM_FUNC_CFG_INPUT_FLAGS_TRUSTED_VF_ENABLE :
		    HWRM_FUNC_CFG_INPUT_FLAGS_TRUSTED_VF_DISABLE;
	}
	if (softc->hwrm_spec_code >= 0x10701) {
		flags |= vf->flags & BNXT_VF_SPOOFCHK ?
		    HWRM_FUNC_CFG_INPUT_FLAGS_SRC_MAC_ADDR_CHECK_ENABLE :
		    HWRM_FUNC_CFG_INPUT_FLAGS_SRC_MAC_ADDR_CHECK_DISABLE;
	}
	BNXT_SRIOV_UNLOCK(softc);
	req.flags = htole32(flags);

	BNXT_HWRM_LOCK(softc);
	rc = _hwrm_send_message(softc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(softc);
	if (rc)
		device_printf(softc->dev, "hwrm_func_cfg failed (error:%d)\n", rc);

	return rc;
}

int bnxt_approve_mac(struct bnxt_softc *sc)
{

	struct hwrm_func_vf_cfg_input req = (struct hwrm_func_vf_cfg_input){0};
	struct bnxt_vf_info *vf = &sc->vf;
	uint8_t *mac = vf->mac_addr;
	int rc = 0;

	if (!BNXT_VF(sc))
		return EOPNOTSUPP;

	bnxt_hwrm_cmd_hdr_init(sc, &req, HWRM_FUNC_VF_CFG);
	req.enables = htole32(HWRM_FUNC_VF_CFG_INPUT_ENABLES_DFLT_MAC_ADDR);
	memcpy(req.dflt_mac_addr, mac, ETHER_ADDR_LEN);

	BNXT_HWRM_LOCK(sc);
	rc = _hwrm_send_message(sc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(sc);

	if (rc) {
		device_printf(sc->dev,
		"VF MAC %02x:%02x:%02x:%02x:%02x:%02x not approved by PF (rc=%d)\n",
		mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], rc);
		return EADDRNOTAVAIL;
	}
	return rc;
}

void
bnxt_update_vf_mac(struct bnxt_softc *sc)
{
	int rc = 0;
	struct hwrm_func_qcaps_input req = {0};
	struct hwrm_func_qcaps_output *resp =
	    (void *)sc->hwrm_cmd_resp.idi_vaddr;
	bool inform_pf = false;

	bnxt_hwrm_cmd_hdr_init(sc, &req, HWRM_FUNC_QCAPS);
	req.fid = htole16(0xffff);

	BNXT_HWRM_LOCK(sc);
	rc = _hwrm_send_message(sc, &req, sizeof(req));
	if (rc)
		goto update_vf_mac_exit;

	if (!bnxt_eth_addr_equal(resp->mac_address, sc->vf.mac_addr)) {
		memcpy(sc->vf.mac_addr, resp->mac_address, ETHER_ADDR_LEN);
		if (!bnxt_eth_addr_valid(sc->vf.mac_addr))
			inform_pf = true;
	}

	if (bnxt_eth_addr_valid(sc->vf.mac_addr)) {
		iflib_set_mac(sc->ctx, sc->vf.mac_addr);
		memcpy(sc->func.mac_addr, sc->vf.mac_addr, ETHER_ADDR_LEN);
	}

update_vf_mac_exit:
	BNXT_HWRM_UNLOCK(sc);
	if (inform_pf)
		bnxt_approve_mac(sc);
}

static int
bnxt_hwrm_fwd_err_resp(struct bnxt_softc *softc, struct bnxt_vf_info *vf,
		       u32 msg_size)
{
	struct hwrm_reject_fwd_resp_input req;

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_REJECT_FWD_RESP);

	if (msg_size > sizeof(req.encap_request))
		msg_size = sizeof(req.encap_request);

	req.target_id = htole16(vf->fw_fid);
	req.encap_resp_target_id = htole16(vf->fw_fid);
	memcpy(&req.encap_request, vf->hwrm_cmd_req_addr, msg_size);

	BNXT_HWRM_LOCK(softc);
	int rc = _hwrm_send_message(softc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(softc);
	if (rc)
		device_printf(softc->dev, "hwrm_fwd_err_resp failed (error=%d)\n", rc);

	return rc;
}

static int
bnxt_hwrm_exec_fwd_resp(struct bnxt_softc *softc, struct bnxt_vf_info *vf,
			u32 msg_size)
{
	struct hwrm_exec_fwd_resp_input req;

	if (BNXT_EXEC_FWD_RESP_SIZE_ERR(msg_size))
		return bnxt_hwrm_fwd_err_resp(softc, vf, msg_size);

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_EXEC_FWD_RESP);

	req.target_id = htole16(vf->fw_fid);
	req.encap_resp_target_id = htole16(vf->fw_fid);
	memcpy(&req.encap_request, vf->hwrm_cmd_req_addr, msg_size);

	BNXT_HWRM_LOCK(softc);
	int rc = _hwrm_send_message(softc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(softc);
	if (rc)
		device_printf(softc->dev, "hwrm_exec_fw_resp failed (error=%d)\n", rc);

	return rc;
}

static int
bnxt_hwrm_func_qcfg_flags(struct bnxt_softc *softc, struct bnxt_vf_info *vf)
{
	struct hwrm_func_qcfg_input req;
	struct hwrm_func_qcfg_output *resp =
		(void *)softc->hwrm_cmd_resp.idi_vaddr;

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_FUNC_QCFG);

	req.fid = htole16(BNXT_PF(softc) ? vf->fw_fid : 0xffff);

	BNXT_HWRM_LOCK(softc);
	int rc = _hwrm_send_message(softc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(softc);
	if (!rc)
		vf->func_qcfg_flags = le16toh(resp->flags);

	return rc;
}

bool
bnxt_is_trusted_vf(struct bnxt_softc *softc, struct bnxt_vf_info *vf)
{
	bnxt_hwrm_func_qcfg_flags(softc, vf);
	return !!(vf->func_qcfg_flags & HWRM_FUNC_QCFG_OUTPUT_FLAGS_TRUSTED_VF);
}

bool bnxt_promisc_ok(struct bnxt_softc *softc)
{
	if (BNXT_VF(softc) && !bnxt_is_trusted_vf(softc, &softc->vf))
		return false;
	return true;
}

static int
bnxt_hwrm_set_trusted_vf(struct bnxt_softc *softc, struct bnxt_vf_info *vf,
    bool trusted)
{
	struct hwrm_func_cfg_input req = {0};
	int rc;

	if (!(softc->fw_cap & BNXT_FW_CAP_TRUSTED_VF))
		return (EOPNOTSUPP);

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_FUNC_CFG);

	req.fid = htole16(vf->fw_fid);

	if (trusted)
		req.flags = htole32(HWRM_FUNC_CFG_INPUT_FLAGS_TRUSTED_VF_ENABLE);
	else
		req.flags = htole32(HWRM_FUNC_CFG_INPUT_FLAGS_TRUSTED_VF_DISABLE);

	BNXT_HWRM_LOCK(softc);
	rc = _hwrm_send_message(softc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(softc);
	if (rc)
		device_printf(softc->dev, "bnxt_hwrm_set_trusted_vf failed. rc:%d\n", rc);

	return rc;
}

int
bnxt_set_vf_trust(struct bnxt_softc *softc, int vf_id, bool trusted)
{
	int rc;
	struct bnxt_vf_info *vf = NULL;

	BNXT_SRIOV_LOCK(softc);
	if (softc->pf.num_vfs == 0 || vf_id >= softc->pf.num_vfs) {
		BNXT_SRIOV_UNLOCK(softc);
		return (ENOENT);
	}
	vf = &softc->pf.vf[vf_id];

	BNXT_SRIOV_UNLOCK(softc);

	rc = bnxt_hwrm_set_trusted_vf(softc, vf, trusted);
	if (rc == 0) {
		BNXT_SRIOV_LOCK(softc);
		if (softc->pf.num_vfs != 0 && vf_id < softc->pf.num_vfs) {
			vf = &softc->pf.vf[vf_id];
			if (trusted)
				vf->flags |= BNXT_VF_TRUST;
			else
				vf->flags &= ~BNXT_VF_TRUST;
		}
		BNXT_SRIOV_UNLOCK(softc);
	}
	return rc;
}

static int
bnxt_vf_configure_mac(struct bnxt_softc *softc, struct bnxt_vf_info *vf)
{
	u32 msg_size = sizeof(struct hwrm_func_vf_cfg_input);
	struct hwrm_func_vf_cfg_input *req =
		(struct hwrm_func_vf_cfg_input *)vf->hwrm_cmd_req_addr;
	u8 mac[ETHER_ADDR_LEN];
	int rc;

	/* Allow VF to set a valid MAC address, if trust is set to on or
	 * if the PF assigned MAC address is zero
	 */
	if (req->enables &
	    htole32(HWRM_FUNC_VF_CFG_INPUT_ENABLES_DFLT_MAC_ADDR)) {
		bool trust = bnxt_is_trusted_vf(softc, vf);

		if (bnxt_eth_addr_valid(req->dflt_mac_addr) &&
		    (trust || !bnxt_eth_addr_valid(vf->mac_addr) ||
		     bnxt_eth_addr_equal(req->dflt_mac_addr, vf->mac_addr))) {
			bnxt_eth_addr_copy(mac, req->dflt_mac_addr);
			rc = bnxt_hwrm_exec_fwd_resp(softc, vf, msg_size);
			if (rc == 0) {
				BNXT_SRIOV_LOCK(softc);
				bnxt_eth_addr_copy(vf->vf_mac_addr, mac);
				BNXT_SRIOV_UNLOCK(softc);
			}
			return (rc);
		}
		return bnxt_hwrm_fwd_err_resp(softc, vf, msg_size);
	}
	return bnxt_hwrm_exec_fwd_resp(softc, vf, msg_size);
}

static int bnxt_vf_validate_set_mac(struct bnxt_softc *softc, struct bnxt_vf_info *vf)
{
	u32 msg_size = sizeof(struct hwrm_cfa_l2_filter_alloc_input);
	struct hwrm_cfa_l2_filter_alloc_input *req =
		(struct hwrm_cfa_l2_filter_alloc_input *)vf->hwrm_cmd_req_addr;
	bool mac_ok = false;

	if (!bnxt_eth_addr_valid((const uint8_t *)req->l2_addr))
		return bnxt_hwrm_fwd_err_resp(softc, vf, msg_size);

	/* Allow VF to set a valid MAC address, if trust is set to on.
	 * Or VF MAC address must first match MAC address in PF's context.
	 * Otherwise, it must match the VF MAC address if firmware spec >=
	 * 1.2.2
	 */
	if (bnxt_is_trusted_vf(softc, vf)) {
		mac_ok = true;
	} else if (bnxt_eth_addr_valid(vf->mac_addr)) {
		if (bnxt_eth_addr_equal((const uint8_t *)req->l2_addr, vf->mac_addr))
			mac_ok = true;
	} else if (bnxt_eth_addr_valid(vf->vf_mac_addr)) {
		if (bnxt_eth_addr_equal((const uint8_t *)req->l2_addr, vf->vf_mac_addr))
			mac_ok = true;
	} else {
		mac_ok = true;
	}
	if (mac_ok)
		return bnxt_hwrm_exec_fwd_resp(softc, vf, msg_size);

	return bnxt_hwrm_fwd_err_resp(softc, vf, msg_size);
}

static int bnxt_vf_req_validate_snd(struct bnxt_softc *softc, struct bnxt_vf_info *vf)
{
	int rc = 0;
	struct input *encap_req = vf->hwrm_cmd_req_addr;
	uint16_t req_type = le16toh(encap_req->req_type);

	switch (req_type) {
	case HWRM_FUNC_VF_CFG:
		rc = bnxt_vf_configure_mac(softc, vf);
		break;
	case HWRM_CFA_L2_FILTER_ALLOC:
		rc = bnxt_vf_validate_set_mac(softc, vf);
		break;
	case HWRM_FUNC_CFG:
		rc = bnxt_hwrm_exec_fwd_resp(
			softc, vf, sizeof(struct hwrm_func_cfg_input));
		break;
	case HWRM_PORT_PHY_QCFG:
		/* ckp todo: Disable set VF link command now, enable it later
		 * Auto neg works as of now.
		 * rc = bnxt_vf_set_link(softc, vf);
		 */
		break;
	default:
		rc = bnxt_hwrm_fwd_err_resp(softc, vf, softc->hwrm_max_req_len);
		break;
	}
	return rc;
}

void bnxt_hwrm_exec_fwd_req(struct bnxt_softc *softc)
{
	int active_vfs = softc->pf.active_vfs;
	int i = 0;
	ssize_t vf_idx;

	/* Scan through VF's and process commands */
	while (1) {
		bit_ffs_at(softc->pf.vf_event_bmap, i, active_vfs, &vf_idx);
		if (vf_idx == -1)
			break;

		bit_clear(softc->pf.vf_event_bmap, vf_idx);
		bnxt_vf_req_validate_snd(softc, &softc->pf.vf[vf_idx]);
		i = vf_idx + 1;
	}
}

/* destroy VF sysctls when VFs are removed / PF detaches. */
void
bnxt_destroy_trusted_vf_sysctls(struct bnxt_softc *softc)
{
	sysctl_ctx_free(&softc->pf.sysctl_ctx);
}

/* Handler for: dev.bnxt.<unit>.vf<N>.trusted  (0/1) */
static int
bnxt_sysctl_vf_trusted(SYSCTL_HANDLER_ARGS)
{
	struct bnxt_softc *softc = (struct bnxt_softc *)arg1;
	int vf_id = (int)arg2;
	int val, rc;

	BNXT_SRIOV_LOCK(softc);
	if (softc->pf.num_vfs == 0 || vf_id < 0 || vf_id >= softc->pf.num_vfs) {
		BNXT_SRIOV_UNLOCK(softc);
		return (ENOENT);
	}
	val = (softc->pf.vf[vf_id].flags & BNXT_VF_TRUST) ? 1 : 0;
	BNXT_SRIOV_UNLOCK(softc);

	rc = sysctl_handle_int(oidp, &val, 0, req);
	if (rc)
		return rc;

	/* If no new value supplied, it was a READ */
	if (req->newptr == NULL)
		return 0;

	/* WRITE path: 'val' now holds the user's 0/1 */
	if (val != 0 && val != 1)
		return (EINVAL);

	rc = bnxt_set_vf_trust(softc, vf_id, (val != 0));

	return rc;
}

/*
 * Create per-VF sysctls:
 *   dev.bnxt.<unit>.vf0.trusted
 *   dev.bnxt.<unit>.vf1.trusted
 *   ..
 */
int
bnxt_create_trusted_vf_sysctls(struct bnxt_softc *softc, uint16_t num_vfs)
{
	struct sysctl_oid_list *root_list;
	struct sysctl_oid *vf_node;
	char node_name[16];

	/* use the device's sysctl tree as root: dev.bnxt.<unit>. */
	sysctl_ctx_init(&softc->pf.sysctl_ctx);
	root_list = SYSCTL_CHILDREN(device_get_sysctl_tree(softc->dev));

	for (int i = 0; i < num_vfs; i++) {
		snprintf(node_name, sizeof(node_name), "vf%d", i);

		/* dev.bnxt.<unit>.vfN */
		vf_node = SYSCTL_ADD_NODE(&softc->pf.sysctl_ctx,
					  root_list, OID_AUTO,
					  node_name, CTLFLAG_RW, 0, "VF node");

		/* dev.bnxt.<unit>.vfN.trusted */
		SYSCTL_ADD_PROC(&softc->pf.sysctl_ctx,
				SYSCTL_CHILDREN(vf_node),
				OID_AUTO, "trusted",
				CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE,
				softc, i, bnxt_sysctl_vf_trusted, "I",
				"0=untrusted (default), 1=trusted");
	}
	return 0;
}

static int
bnxt_hwrm_set_vf_spoofchk(struct bnxt_softc *sc, struct bnxt_vf_info *vf,
			  bool enable)
{
	struct hwrm_func_cfg_input req = {0};
	int rc = 0;

	if (sc->hwrm_spec_code < 0x10701)
		return (EOPNOTSUPP);

	bnxt_hwrm_cmd_hdr_init(sc, &req, HWRM_FUNC_CFG);

	req.fid = htole16(vf->fw_fid);
	req.flags = htole32(enable ?
		    HWRM_FUNC_CFG_INPUT_FLAGS_SRC_MAC_ADDR_CHECK_ENABLE :
		    HWRM_FUNC_CFG_INPUT_FLAGS_SRC_MAC_ADDR_CHECK_DISABLE);

	BNXT_HWRM_LOCK(sc);
	rc = _hwrm_send_message(sc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(sc);
	if (rc)
		device_printf(sc->dev, "bnxt_hwrm_set_vf_spoofchk failed. rc:%d\n", rc);

	return rc;
}

int
bnxt_set_vf_spoofchk(struct bnxt_softc *sc, int vf_id, bool enable)
{
	struct bnxt_vf_info *vf;
	int rc;

	BNXT_SRIOV_LOCK(sc);
	if (sc->pf.num_vfs == 0 || vf_id >= sc->pf.num_vfs) {
		BNXT_SRIOV_UNLOCK(sc);
		return (ENOENT);
	}
	vf = &sc->pf.vf[vf_id];
	BNXT_SRIOV_UNLOCK(sc);

	rc = bnxt_hwrm_set_vf_spoofchk(sc, vf, enable);
	if (rc == 0) {
		BNXT_SRIOV_LOCK(sc);
		if (sc->pf.num_vfs != 0 && vf_id < sc->pf.num_vfs) {
			vf = &sc->pf.vf[vf_id];
			if (enable)
				vf->flags |= BNXT_VF_SPOOFCHK;
			else
				vf->flags &= ~BNXT_VF_SPOOFCHK;
		}
		BNXT_SRIOV_UNLOCK(sc);
	}
	return rc;
}

static int
bnxt_sysctl_vf_spoofchk(SYSCTL_HANDLER_ARGS)
{
	struct bnxt_softc *sc = (struct bnxt_softc *)arg1;
	int vf_id = (int)arg2;
	int val, rc;

	BNXT_SRIOV_LOCK(sc);
	if (sc->pf.num_vfs == 0 || vf_id >= sc->pf.num_vfs) {
		BNXT_SRIOV_UNLOCK(sc);
		return (ENOENT);
	}
	val = (sc->pf.vf[vf_id].flags & BNXT_VF_SPOOFCHK) ? 1 : 0;
	BNXT_SRIOV_UNLOCK(sc);

	rc = sysctl_handle_int(oidp, &val, 0, req);
	if (rc || req->newptr == NULL)
		return rc;

	if (val != 0 && val != 1)
		return (EINVAL);

	return bnxt_set_vf_spoofchk(sc, vf_id, val != 0);
}

/*
 * Create per-VF spoofchk:
 *   dev.bnxt.<unit>.vf0.spoofchk
 *   dev.bnxt.<unit>.vf1.spoofchk
 *   ..
 */
int
bnxt_create_spoofchk_vf_sysctls(struct bnxt_softc *softc, uint16_t num_vfs)
{
	struct sysctl_oid_list *root_list;
	struct sysctl_oid *vf_node;
	char node_name[16];

	/* Reuse the same ctx & root tree as trusted vf */
	root_list = SYSCTL_CHILDREN(device_get_sysctl_tree(softc->dev));

	for (int i = 0; i < num_vfs; i++) {
		snprintf(node_name, sizeof(node_name), "vf%d", i);

		vf_node = SYSCTL_ADD_NODE(&softc->pf.sysctl_ctx,
					  root_list, OID_AUTO,
					  node_name, CTLFLAG_RW, 0, "VF node");

		SYSCTL_ADD_PROC(&softc->pf.sysctl_ctx,
				SYSCTL_CHILDREN(vf_node),
				OID_AUTO, "spoofchk",
				CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE,
				softc, i, bnxt_sysctl_vf_spoofchk, "I",
				"0=spoofchk off, 1=spoofchk on");
	}
	return 0;
}

static int
bnxt_hwrm_func_vf_resc_cfg(struct bnxt_softc *softc, int num_vfs, bool reset)
{
	struct hwrm_func_vf_resource_cfg_input req = {0};
	struct bnxt_pf_info *pf = &softc->pf;
	struct bnxt_func_qcfg *fn_qcfg = &softc->fn_qcfg;
	struct bnxt_hw_resc *hw_resc = &softc->hw_resc;
	int i, rc;
	uint16_t msix_val = 0;

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_FUNC_VF_RESOURCE_CFG);
	struct bnxt_resc_map resc_table[] = {
		{ &req.min_tx_rings,		&req.max_tx_rings,	hw_resc->max_tx_rings,		fn_qcfg->alloc_tx_rings },
		{ &req.min_rx_rings,		&req.max_rx_rings,	hw_resc->max_rx_rings,		fn_qcfg->alloc_rx_rings },
		{ &req.min_cmpl_rings,		&req.max_cmpl_rings,	hw_resc->max_cp_rings,		fn_qcfg->alloc_completion_rings },
		{ &req.min_stat_ctx,		&req.max_stat_ctx,	hw_resc->max_stat_ctxs,		fn_qcfg->alloc_stat_ctx },
		{ &req.min_vnics,		&req.max_vnics,		hw_resc->max_vnics,		fn_qcfg->alloc_vnics },
		{ &req.min_hw_ring_grps,	&req.max_hw_ring_grps,	hw_resc->max_hw_ring_grps,	fn_qcfg->alloc_hw_ring_grps },
		{ &req.min_rsscos_ctx,		&req.max_rsscos_ctx,	hw_resc->max_rsscos_ctxs,	fn_qcfg->alloc_rss_ctx },
		{ &req.min_l2_ctxs,		&req.max_l2_ctxs,	hw_resc->max_l2_ctxs,		fn_qcfg->alloc_l2_ctx },
	};

	for (i = 0; i < sizeof(resc_table) / sizeof(resc_table[0]); i++) {
		rc = bnxt_set_vf_resc_field(resc_table[i].min_field,
					    resc_table[i].max_field,
					    resc_table[i].hw_max,
					    resc_table[i].pf_alloc,
					    num_vfs);
		if (rc)
			return rc;
	}

	if (hw_resc->max_irqs > fn_qcfg->alloc_msix && num_vfs > 0)
		msix_val = (hw_resc->max_irqs - fn_qcfg->alloc_msix) / num_vfs;

	req.max_msix = htole16(msix_val);

	for (i = 0; i < num_vfs; i++) {
		struct bnxt_vf_info *vf = &pf->vf[i];

		vf->fw_fid = pf->first_vf_id + i;
		if (reset) {
			rc = bnxt_set_vf_params(softc, i);
			if (rc)
				break;
		}

		req.vf_id = htole16(vf->fw_fid);

		BNXT_HWRM_LOCK(softc);
		rc = _hwrm_send_message(softc, &req, sizeof(req));
		BNXT_HWRM_UNLOCK(softc);

		if (rc) {
			device_printf(softc->dev, "HWRM_FUNC_VF_RESOURCE_CFG req dump:\n");
			break;
		}

		pf->active_vfs = i + 1;

		vf->min_tx_rings    = le16toh(req.min_tx_rings);
		vf->min_rx_rings    = le16toh(req.min_rx_rings);
		vf->min_cp_rings    = le16toh(req.min_cmpl_rings);
		vf->min_stat_ctxs   = le16toh(req.min_stat_ctx);
		vf->min_ring_grps   = le16toh(req.min_hw_ring_grps);
		vf->min_vnics       = le16toh(req.min_vnics);
	}

	if (pf->active_vfs)
		memcpy(&softc->vf_resc_cfg_input, &req,
		       sizeof(struct hwrm_func_vf_resource_cfg_input));

	return rc;
}

static int
bnxt_hwrm_func_buf_rgtr(struct bnxt_softc *softc)
{
	int rc;
	struct hwrm_func_buf_rgtr_input req;

	bnxt_hwrm_cmd_hdr_init(softc, &req, HWRM_FUNC_BUF_RGTR);

	req.req_buf_num_pages = htole16(softc->pf.hwrm_cmd_req_pages);
	req.req_buf_page_size = htole16(softc->pf.vf_hwrm_cmd_req_page_shift);
	req.req_buf_len = htole16(BNXT_HWRM_REQ_MAX_SIZE);
	req.req_buf_page_addr0 = htole64(softc->pf.hwrm_cmd_req_dma_addr[0]);
	req.req_buf_page_addr1 = htole64(softc->pf.hwrm_cmd_req_dma_addr[1]);
	req.req_buf_page_addr2 = htole64(softc->pf.hwrm_cmd_req_dma_addr[2]);
	req.req_buf_page_addr3 = htole64(softc->pf.hwrm_cmd_req_dma_addr[3]);

	BNXT_HWRM_LOCK(softc);
	rc = _hwrm_send_message(softc, &req, sizeof(req));
	BNXT_HWRM_UNLOCK(softc);

	return rc;
}

static void
bnxt_set_vf_attr(struct bnxt_softc *softc, int num_vfs)
{
	int i;
	struct bnxt_vf_info *vf;

	for (i = 0; i < num_vfs; i++) {
		vf = &softc->pf.vf[i];
		memset(vf, 0, sizeof(*vf));
	}
}

static int
bnxt_alloc_vf_resources(struct bnxt_softc *softc, int num_vfs)
{
	u32 nr_pages, size, i, j, k = 0;
	u32 page_size, reqs_per_page;
	void *p;
	int rc;

	p = malloc((size_t)num_vfs * sizeof(struct bnxt_vf_info), M_DEVBUF,
	    M_WAITOK | M_ZERO);
	if (p == NULL)
		return (ENOMEM);

	softc->pf.vf = p;
	bnxt_set_vf_attr(softc, num_vfs);

	size = num_vfs * BNXT_HWRM_REQ_MAX_SIZE;
	page_size = BNXT_PAGE_SIZE;
	softc->pf.vf_hwrm_cmd_req_page_shift = BNXT_PAGE_SHIFT;
	while (size > page_size * BNXT_MAX_VF_CMD_FWD_PAGES) {
		page_size *= 2;
		softc->pf.vf_hwrm_cmd_req_page_shift++;
	}
	nr_pages = howmany(size, page_size);
	reqs_per_page = page_size / BNXT_HWRM_REQ_MAX_SIZE;

	for (i = 0; i < nr_pages; i++) {
		memset(&softc->pf.hwrm_cmd_req_mem[i], 0,
		    sizeof(softc->pf.hwrm_cmd_req_mem[i]));
		rc = iflib_dma_alloc(softc->ctx, page_size,
		    &softc->pf.hwrm_cmd_req_mem[i], 0);
		if (rc != 0) {
			for (j = 0; j < i; j++) {
				iflib_dma_free(&softc->pf.hwrm_cmd_req_mem[j]);
				softc->pf.hwrm_cmd_req_addr[j] = NULL;
				softc->pf.hwrm_cmd_req_dma_addr[j] = 0;
			}
			free(softc->pf.vf, M_DEVBUF);
			softc->pf.vf = NULL;
			return (ENOMEM);
		}
		softc->pf.hwrm_cmd_req_addr[i] =
		    softc->pf.hwrm_cmd_req_mem[i].idi_vaddr;
		softc->pf.hwrm_cmd_req_dma_addr[i] =
		    softc->pf.hwrm_cmd_req_mem[i].idi_paddr;

		for (j = 0; j < reqs_per_page && k < num_vfs; j++) {
			struct bnxt_vf_info *vf = &softc->pf.vf[k];

			vf->hwrm_cmd_req_addr = (char *)softc->pf.hwrm_cmd_req_addr[i] +
						j * BNXT_HWRM_REQ_MAX_SIZE;
			vf->hwrm_cmd_req_dma_addr =
				softc->pf.hwrm_cmd_req_dma_addr[i] + j *
				BNXT_HWRM_REQ_MAX_SIZE;
			k++;
		}
	}

	softc->pf.vf_event_bmap = bit_alloc(num_vfs, M_DEVBUF, M_WAITOK);
	if (softc->pf.vf_event_bmap == NULL) {
		for (i = 0; i < nr_pages; i++) {
			iflib_dma_free(&softc->pf.hwrm_cmd_req_mem[i]);
			softc->pf.hwrm_cmd_req_addr[i] = NULL;
			softc->pf.hwrm_cmd_req_dma_addr[i] = 0;
		}
		free(softc->pf.vf, M_DEVBUF);
		softc->pf.vf = NULL;
		return (ENOMEM);
	}

	softc->pf.hwrm_cmd_req_pages = nr_pages;

	return (0);
}

int bnxt_cfg_hw_sriov(struct bnxt_softc *softc, uint16_t *num_vfs, bool reset)
{
	int rc;

	rc = bnxt_hwrm_func_buf_rgtr(softc);
	if (rc) {
		device_printf(softc->dev, "hwrm func buf rgtr failed (error=%d)\n", rc);
		return (EIO);
	}

	rc = bnxt_hwrm_func_vf_resc_cfg(softc, *num_vfs, reset);
	if (rc) {
		device_printf(softc->dev, "hwrm func VF resc config failed (error=%d)\n", rc);
		return (EIO);
	}

	return (0);
}

int
bnxt_iov_init(if_ctx_t ctx, uint16_t num_vfs, const nvlist_t *params)
{
	int rc;
	if_t ifp = iflib_get_ifp(ctx);
	struct bnxt_softc *softc = iflib_get_softc(ctx);
	bool admin_up = !!(if_getflags(ifp) & IFF_UP);
	bool running = iflib_is_running(ctx);

	if (!admin_up || !running) {
		device_printf(softc->dev, "PF is down, rejecting VF creation\n");
		return ENETDOWN;
	}

	if (num_vfs > BNXT_MAX_VFS) {
		device_printf(softc->dev, "Requested %u VFs exceeds maximum supported (%u)\n",
			      num_vfs, BNXT_MAX_VFS);
		return ERANGE;
	}

	/*
	 * Initialize SR-IOV lock before creating any SR-IOV state, so sysctl/VF
	 * paths can safely synchronize and error paths can always destroy it.
	 */
	BNXT_SRIOV_LOCK_INIT(softc, device_get_nameunit(softc->dev));

	rc = bnxt_alloc_vf_resources(softc, num_vfs);
	if (rc) {
		device_printf(softc->dev, "VF resource alloc failed (error=%d)\n", rc);
		goto fail_lock;
	}

	rc = bnxt_cfg_hw_sriov(softc, &num_vfs, false);
	if (rc)
		goto fail_free_vf_resc;

	rc = bnxt_create_trusted_vf_sysctls(softc, num_vfs);
	if (rc) {
		device_printf(softc->dev, "trusted VF sysctl creation failed (error=%d)\n", rc);
		goto fail_free_hwrm_vf_resc;
	}

	rc = bnxt_create_spoofchk_vf_sysctls(softc, num_vfs);
	if (rc) {
		device_printf(softc->dev, "spoof check VF sysctl creation failed (error=%d)\n", rc);
		goto fail_free_hwrm_vf_resc;
	}

	BNXT_SRIOV_LOCK(softc);
	softc->pf.num_vfs = num_vfs;
	BNXT_SRIOV_UNLOCK(softc);

	return 0;

fail_free_hwrm_vf_resc:
	bnxt_hwrm_func_vf_resource_free(softc, num_vfs);
fail_free_vf_resc:
	bnxt_free_vf_resources(softc);
fail_lock:
	BNXT_SRIOV_LOCK_DESTROY(softc);
	return rc;
}

void bnxt_sriov_attach(struct bnxt_softc *softc)
{
	int rc;
	device_t dev = softc->dev;
	nvlist_t *pf_schema, *vf_schema;

	pf_schema = pci_iov_schema_alloc_node();
	vf_schema = pci_iov_schema_alloc_node();

	/* Optionally add VF-specific attributes to the VF schema */
	pci_iov_schema_add_unicast_mac(vf_schema, "mac-addr", 0, NULL);
	pci_iov_schema_add_bool(vf_schema, "mac-anti-spoof", IOV_SCHEMA_HASDEFAULT, FALSE);
	pci_iov_schema_add_bool(vf_schema, "trust", IOV_SCHEMA_HASDEFAULT, FALSE);

	/* Attach SR-IOV schemas to the device */
	rc = pci_iov_attach(dev, pf_schema, vf_schema);
	if (rc)
		device_printf(dev, "Failed to initialize SR-IOV (error=%d)\n", rc);
	else
		softc->pf.iov_attached = true;
}

#else

void
bnxt_sriov_attach(struct bnxt_softc *softc __unused)
{
}

int
bnxt_cfg_hw_sriov(struct bnxt_softc *softc __unused,
    uint16_t *num_vfs __unused, bool reset __unused)
{
	return (0);
}

int
bnxt_approve_mac(struct bnxt_softc *sc __unused)
{
	return (0);
}

void
bnxt_hwrm_exec_fwd_req(struct bnxt_softc *softc __unused)
{
}

bool
bnxt_promisc_ok(struct bnxt_softc *softc __unused)
{
	return (true);
}

void
bnxt_update_vf_mac(struct bnxt_softc *sc __unused)
{
}
#endif

void bnxt_reenable_sriov(struct bnxt_softc *bp)
{
	if (BNXT_PF(bp)) {
		struct bnxt_pf_info *pf = &bp->pf;
		uint16_t n = pf->active_vfs;

		if (n)
			bnxt_cfg_hw_sriov(bp, &n, true);
	}
}
