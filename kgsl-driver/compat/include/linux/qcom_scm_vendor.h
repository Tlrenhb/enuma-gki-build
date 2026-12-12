/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * QCOM SCM operations used by the KGSL 15.0 driver that are not declared
 * in the ACK 6.6.144 qcom_scm.h.  Prototypes are copied verbatim from
 * include/linux/firmware/qcom/qcom_scm.h of the public QCOM 6.6.144
 * kernel.  None of these are implemented or exported by the enuma ACK
 * 6.6.144 tree; the declarations keep object compilation possible and
 * the missing exports are reported separately.
 */
#ifndef __QCOM_SCM_VENDOR_H
#define __QCOM_SCM_VENDOR_H

#include <linux/types.h>

/* PAS */
extern int qcom_scm_pas_shutdown_retry(u32 peripheral);

/* IO */
extern int qcom_scm_io_reset(void);

/* KGSL */
extern int qcom_scm_kgsl_set_smmu_aperture(unsigned int num_context_bank);
extern int qcom_scm_kgsl_set_smmu_lpac_aperture(unsigned int num_context_bank);
extern int qcom_scm_kgsl_init_regs(u32 gpu_req);
extern int qcom_scm_kgsl_dcvs_tuning(u32 mingap, u32 penalty, u32 numbusy);

/* DCVS */
extern bool qcom_scm_dcvs_core_available(void);
extern bool qcom_scm_dcvs_ca_available(void);
extern int qcom_scm_dcvs_reset(void);
extern int qcom_scm_dcvs_init_v2(phys_addr_t addr, size_t size, int *version);
extern int qcom_scm_dcvs_init_ca_v2(phys_addr_t addr, size_t size);
extern int qcom_scm_dcvs_update(int level, s64 total_time, s64 busy_time);
extern int qcom_scm_dcvs_update_v2(int level, s64 total_time, s64 busy_time);
extern int qcom_scm_dcvs_update_ca_v2(int level, s64 total_time, s64 busy_time,
				      int context_count);

#endif /* __QCOM_SCM_VENDOR_H */
