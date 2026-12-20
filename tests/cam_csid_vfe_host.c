/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "QcomCamCsid.h"
#include "QcomCamVfe.h"

typedef struct {
    uint32_t csid_top_st, csid_rx_st, csid_bd_st, csid_rdi_st;
    uint32_t csid_rx_cfg0, csid_rdi_cfg0, csid_rdi_ctrl, csid_rup_aup;
    uint32_t vfe_addr, vfe_incr, vfe_cfg;
    uint32_t smmu_scr0, smmu_smr0, smmu_s2cr0, smmu_cb_sctlr;
    uint32_t smmu_smr_written, smmu_s2cr_written, smmu_tlbsync;
    int      lock_calls, unlock_calls;
} FakeCv;

static uint32_t cv_rd(void *ctx, uint32_t region, uint32_t off)
{
    FakeCv *f = (FakeCv *)ctx;
    if (region == QCOM_CAM_REG_CSID_LITE0) {
        if (off == CSID780_HW_VERSION) return 0x07080000U;
        if (off == CSID780_TOP_IRQ_STATUS) return f->csid_top_st;
        if (off == CSID780_RX_IRQ_STATUS) return f->csid_rx_st;
        if (off == CSID780_BUF_DONE_IRQ_STATUS) return f->csid_bd_st;
        if (off == CSID780_RDI_IRQ_STATUS(0U)) return f->csid_rdi_st;
        return 0U;
    }
    if (region == QCOM_CAM_REG_APPS_SMMU) {
        if (off == 0x000U) return f->smmu_scr0;
        if (off == 0x020U) return 4U; /* 4 SMRs */
        if (off == 0x024U) return 16U; /* 16 CBs, 4K page, numPage=2 -> cbBase=0x2000 */
        if (off == 0x0800U) return f->smmu_smr0;
        if (off == 0x0C00U) return f->smmu_s2cr0;
        if (off >= 0x0C00U && off < 0x0C10U) return 0x00020000U;
        if (off >= 0x2000U) return f->smmu_cb_sctlr;
    }
    return 0U;
}

static void cv_wr(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    FakeCv *f = (FakeCv *)ctx;
    if (region == QCOM_CAM_REG_CSID_LITE0) {
        if (off == CSID780_RST_CMD) f->csid_top_st = CSID780_TOP_IRQ_RESET_DONE;
        if (off == CSID780_TOP_IRQ_CLEAR) f->csid_top_st &= ~val;
        if (off == CSID780_RX_IRQ_CLEAR) f->csid_rx_st &= ~val;
        if (off == CSID780_BUF_DONE_IRQ_CLEAR) f->csid_bd_st &= ~val;
        if (off == CSID780_RDI_IRQ_CLEAR(0U)) f->csid_rdi_st &= ~val;
        if (off == CSID780_RX_CFG0) f->csid_rx_cfg0 = val;
        if (off == CSID780_RDI_CFG0(0U)) f->csid_rdi_cfg0 = val;
        if (off == CSID780_RDI_CTRL(0U)) f->csid_rdi_ctrl = val;
        if (off == CSID780_RUP_AUP_CMD) f->csid_rup_aup = val;
    } else if (region == QCOM_CAM_REG_VFE_LITE0) {
        if (off == VFE780_BUS_WM_IMAGE_ADDR(0U)) f->vfe_addr = val;
        if (off == VFE780_BUS_WM_FRAME_INCR(0U)) f->vfe_incr = val;
        if (off == VFE780_BUS_WM_CFG(0U)) f->vfe_cfg = val;
    } else if (region == QCOM_CAM_REG_APPS_SMMU) {
        if (off >= 0x0800U && off < 0x0810U) f->smmu_smr_written = val;
        if (off >= 0x0C00U && off < 0x0C10U) f->smmu_s2cr_written = val;
        if (off == 0x070U) f->smmu_tlbsync++;
    }
}

static int fake_lock(void *ctx) { ((FakeCv *)ctx)->lock_calls++; return 1; }
static void fake_unlock(void *ctx) { ((FakeCv *)ctx)->unlock_calls++; }

int main(void)
{
    FakeCv f;
    memset(&f, 0, sizeof(f));
    const QcomCamOps ops = { &f, cv_rd, cv_wr, NULL, NULL, NULL, NULL, fake_lock, fake_unlock };

    /* 1. CSID_LITE0 reset, stream config, RUP/AUP, ISR */
    uint32_t ver = 0U;
    assert(qcom_cam_csid_reset(&ops, QCOM_CAM_REG_CSID_LITE0, 0U, NULL, &ver) == 0);
    assert(ver == 0x07080000U);

    const QcomCamCsidConfig ccfg = { 3U, 4U, 0x3210U, 0U, 0U, CSID780_DT_RAW10 };
    qcom_cam_csid_configure_stream(&ops, QCOM_CAM_REG_CSID_LITE0, &ccfg, 1);
    assert(f.csid_rx_cfg0 == (3U | (0x3210U << 4) | (4U << 20)));
    assert((f.csid_rdi_cfg0 & CSID780_RDI_CFG0_EN) != 0U);
    assert(((f.csid_rdi_cfg0 >> 16) & 0x3FU) == CSID780_DT_RAW10);
    assert(f.csid_rdi_ctrl == CSID780_RDI_CTRL_START);

    qcom_cam_csid_rup_aup(&ops, QCOM_CAM_REG_CSID_LITE0, 0U);
    assert(f.csid_rup_aup == ((1U << 4) | (1U << 20)));

    QcomCamCsidIrqEvent ev;
    assert(qcom_cam_csid_handle_irq(&ops, QCOM_CAM_REG_CSID_LITE0, 0U, &ev) == 0);
    f.csid_bd_st  = CSID780_LITE_BUF_DONE_RDI(0U);
    f.csid_rdi_st = CSID780_RDI_IRQ_RUP_DONE;
    assert(qcom_cam_csid_handle_irq(&ops, QCOM_CAM_REG_CSID_LITE0, 0U, &ev) == 1);
    assert(ev.buf_done == 1 && ev.rup_done == 1 && ev.reset_done == 0);

    /* 2. VFE_LITE0 WM0 with 40-bit PA > 4 GiB */
    const uint64_t pa40 = 0x0000000240000100ULL;
    assert(qcom_cam_vfe_wm_start(&ops, QCOM_CAM_REG_VFE_LITE0, 0U, pa40, 5104U, 2296U) == 0);
    assert(f.vfe_addr == (uint32_t)(pa40 >> 8));
    assert(f.vfe_incr == ((5104U * 2296U) >> 8));
    assert(f.vfe_cfg == (VFE780_WM_CFG_EN | VFE780_WM_CFG_MODE));
    assert(qcom_cam_vfe_wm_start(&ops, QCOM_CAM_REG_VFE_LITE0, 0U, 0x101ULL, 5104U, 2296U) < 0); /* unaligned */
    assert(qcom_cam_vfe_wm_start(&ops, QCOM_CAM_REG_VFE_LITE0, 0U, 0x0000020000000000ULL, 5104U, 2296U) < 0); /* >40-bit */

    /* 3. APPS SMMU SID 0x800/0x20 bypass scenarios */
    uint32_t cb = 0U;
    /* Global bypass */
    f.smmu_scr0 = 0U;
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == 0 && cb == QCOM_CAM_SMMU_GLOBAL_BYPASS);
    /* Conflicting translating mapping -> fail closed (-4) */
    f.smmu_scr0 = 1U;
    f.smmu_smr0 = 0x80000000U | (0x0020U << 16) | 0x0800U;
    f.smmu_s2cr0 = 0U; /* type 0 translating */
    f.smmu_cb_sctlr = 1U; /* MMU enabled */
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == -4);
    /* Already bypassed */
    f.smmu_cb_sctlr = 0U;
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == 0 && cb == QCOM_CAM_SMMU_ALREADY_MAPPED);
    /* Free SMR + free CB -> program identity bypass & TLBSYNC */
    f.smmu_smr0 = 0U; f.smmu_s2cr0 = 0x00020000U;
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == 0 && cb == 13U);
    assert(f.smmu_smr_written == (0x80000000U | (0x0020U << 16) | 0x0800U));
    assert(f.smmu_s2cr_written == 13U && f.smmu_tlbsync == 1U);
    assert(f.lock_calls == 4 && f.unlock_calls == 4);

    printf("PASS cam_csid_vfe_host\n");
    return 0;
}
