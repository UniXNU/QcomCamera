/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamVfe.c - SM8550 Titan 780 VFE_LITE (Gen3) write-master DMA & APPS SMMU bypass.
 *
 * Aligns 1:1 with Linux drivers/media/platform/qcom/camss/camss-vfe-gen3.c.
 */
#include "QcomCamVfe.h"

int qcom_cam_vfe_wm_start(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm,
                          uint64_t initial_pa, uint32_t stride, uint32_t height)
{
    if (!ops || stride == 0U || height == 0U) return -1;
    const uint32_t aligned_stride = (stride + 15U) & ~15U;
    const uint64_t frame_bytes    = (uint64_t)aligned_stride * (uint64_t)height;
    if (initial_pa == 0ULL || (initial_pa & 0xFFULL) != 0ULL ||
        initial_pa + frame_bytes > VFE780_MAX_PA) {
        return -2;
    }

    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_CGC_OVERRIDE, VFE780_WM_CGC_OVERRIDE_ALL);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_TEST_BUS_CTRL, 0U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IMAGE_ADDR(wm), (uint32_t)(initial_pa >> 8));
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_FRAME_INCR(wm), (uint32_t)(frame_bytes >> 8));
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IMAGE_CFG_0(wm), VFE780_WM_IMAGE_CFG_DEFAULT);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IMAGE_CFG_2(wm), VFE780_WM_IMAGE_CFG_DEFAULT);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_PACKER_CFG(wm), 0U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_FRAMEDROP_PER(wm), 0U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_FRAMEDROP_PAT(wm), 1U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IRQ_SUB_PER(wm), 0U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IRQ_SUB_PAT(wm), 1U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_MMU_PREF_CFG(wm), 1U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_MMU_PREF_MAX(wm), 0xFFFFFFFFU);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_CFG(wm), VFE780_WM_CFG_EN | VFE780_WM_CFG_MODE);
    return 0;
}

int qcom_cam_vfe_wm_update(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm, uint64_t pa)
{
    if (!ops || pa == 0ULL || (pa & 0xFFULL) != 0ULL || pa >= VFE780_MAX_PA) return -1;
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IMAGE_ADDR(wm), (uint32_t)(pa >> 8));
    return 0;
}

void qcom_cam_vfe_wm_stop(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm)
{
    if (!ops) return;
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_CFG(wm), 0U);
}

int qcom_cam_smmu_ensure_bypass(const QcomCamOps *ops, uint32_t *out_cb)
{
    if (!ops) return -1;
    int locked = 0;
    if (ops->smmu_lock) {
        if (!ops->smmu_lock(ops->ctx)) return -2;
        locked = 1;
    }

    int rc = -3;
    const uint32_t scr0  = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x000U);
    const uint32_t sidr0 = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x020U);
    const uint32_t sidr1 = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x024U);
    if ((scr0 & 1U) == 0U) {
        if (out_cb) *out_cb = QCOM_CAM_SMMU_GLOBAL_BYPASS;
        rc = 0;
        goto out;
    }

    const uint32_t pg_size  = (sidr1 & (1U << 31)) ? 0x10000U : 0x1000U;
    const uint32_t num_page = 1U << (((sidr1 >> 28) & 7U) + 1U);
    const uint32_t num_cb   = sidr1 & 0xFFU;
    uint32_t num_smr        = sidr0 & 0xFFU;
    if (num_smr > 128U) num_smr = 128U;
    const uint32_t cb_base  = num_page * pg_size;
    if (cb_base + pg_size > SM8550_CAM_SZ_APPS_SMMU || num_cb < 10U) goto out;

    uint32_t cb_used[8] = {0};
    uint32_t free_smr = 0xFFFFFFFFU;
    for (uint32_t i = 0; i < num_smr; i++) {
        const uint32_t smr  = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0800U + 4U * i);
        const uint32_t s2cr = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0C00U + 4U * i);
        if (smr & 0x80000000U) {
            const uint32_t id   = smr & 0x7FFFU;
            const uint32_t mask = (smr >> 16) & 0x7FFFU;
            if (((SM8550_CAM_SMMU_SID ^ id) & ~(mask | SM8550_CAM_SMMU_MASK)) == 0U) {
                const uint32_t s2type = (s2cr >> 16) & 3U;
                const uint32_t cb     = s2cr & 0xFFU;
                const uint32_t sctlr  = (s2type == 0U && cb < num_cb)
                                            ? ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_base + cb * pg_size)
                                            : 0xFFFFFFFFU;
                if (s2type == 1U || (s2type == 0U && (sctlr & 1U) == 0U)) {
                    if (out_cb) *out_cb = QCOM_CAM_SMMU_ALREADY_MAPPED;
                    rc = 0;
                    goto out;
                }
                rc = -4; /* conflicting translating mapping for SID 0x800/0x820 */
                goto out;
            }
            if (((s2cr >> 16) & 3U) == 0U) {
                const uint32_t cb = s2cr & 0xFFU;
                if (cb < 256U) cb_used[cb >> 5] |= (1U << (cb & 31U));
            }
        } else if (smr == 0U && s2cr == 0x00020000U && free_smr == 0xFFFFFFFFU) {
            free_smr = i;
        }
    }
    if (free_smr == 0xFFFFFFFFU) { rc = -5; goto out; }

    uint32_t cb_idx = 0xFFFFFFFFU;
    for (int32_t c = (int32_t)num_cb - 3; c >= 8; c--) {
        const uint32_t uc = (uint32_t)c;
        if (cb_base + (uc + 1U) * pg_size > SM8550_CAM_SZ_APPS_SMMU) continue;
        if (cb_used[uc >> 5] & (1U << (uc & 31U))) continue;
        const uint32_t sctlr = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_base + uc * pg_size + 0x00U);
        const uint32_t fsr   = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_base + uc * pg_size + 0x58U);
        const uint32_t cbar  = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 4U * uc);
        const uint32_t cba2r = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 0x800U + 4U * uc);
        if ((sctlr & 0x61U) == 0U && (fsr & ~0x400U) == 0U &&
            ((cbar == 0U && cba2r == 0U) || (cbar == 0x0001F300U && cba2r == 1U))) {
            cb_idx = uc;
            break;
        }
    }
    if (cb_idx == 0xFFFFFFFFU) { rc = -6; goto out; }

    const uint32_t cb_off = cb_base + cb_idx * pg_size;
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x000U, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 0x800U + 4U * cb_idx, 0x00000001U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 0x000U + 4U * cb_idx, 0x0001F300U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x010U, 0x00000060U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x020U, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x024U, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x028U, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x02CU, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x030U, 0x80A000A0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x034U, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x038U, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x03CU, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off + 0x000U, 0x0A5F00E0U);

    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0C00U + 4U * free_smr, cb_idx);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0800U + 4U * free_smr,
              0x80000000U | (SM8550_CAM_SMMU_MASK << 16) | SM8550_CAM_SMMU_SID);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x070U, 0U); /* TLBSYNC */
    for (uint32_t t = 0; t < 1000U; t++) {
        if ((ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x074U) & 1U) == 0U) break;
        if (ops->udelay) ops->udelay(ops->ctx, 10U);
    }
    if (out_cb) *out_cb = cb_idx;
    rc = 0;

out:
    if (locked && ops->smmu_unlock) ops->smmu_unlock(ops->ctx);
    return rc;
}
