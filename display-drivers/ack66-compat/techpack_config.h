/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ACK 6.6 config normalization for the downstream display techpack.
 *
 * The CI .config carries the upstream drm/msm options; the techpack
 * replaces that driver and uses its own CONFIG_DRM_MSM_SDE/DSI/... set.
 * Force-included after the kernel autoconf.h so the C preprocessor sees
 * the same configuration as the techpack Makefile.
 */
#undef CONFIG_DRM_MSM_MODULE
#undef CONFIG_DRM_MSM_MDP4
#undef CONFIG_DRM_MSM_MDP5
#undef CONFIG_DRM_MSM_DPU
#undef CONFIG_DRM_MSM_DP
#undef CONFIG_DRM_MSM_HDMI
#undef CONFIG_DRM_MSM_HDMI_HDCP
#undef CONFIG_DRM_MSM_MDSS
#undef CONFIG_DRM_MSM_DSI_7NM_PHY
#undef CONFIG_DRM_MSM_DSI_10NM_PHY
#undef CONFIG_DRM_MSM_DSI_14NM_PHY
#undef CONFIG_DRM_MSM_DSI_20NM_PHY
#undef CONFIG_DRM_MSM_DSI_28NM_PHY
#undef CONFIG_DRM_MSM_DSI_28NM_8960_PHY

#define CONFIG_DRM_MSM 1
#define CONFIG_DRM_MSM_SDE 1
#define CONFIG_DRM_MSM_DSI 1
#define CONFIG_QCOM_MDSS_PLL 1
#define CONFIG_DSI_PARSER 1
