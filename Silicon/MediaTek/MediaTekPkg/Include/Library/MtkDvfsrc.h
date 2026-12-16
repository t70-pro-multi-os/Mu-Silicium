/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_DVFSRC_H
#define MTK_DVFSRC_H

/* MT6789 stock DVFSRC and SPM. The Windows owner only writes the AP Vcore
 * request field. SPM_DVFS_MISC is read to confirm hardware is in control. */
#define MTK_DVFSRC_BASE              0x10012000U
#define MTK_DVFSRC_BYTES             0x1000U
#define MTK_DVFSRC_BASIC_CONTROL     0x000U
#define MTK_DVFSRC_FORCED            (1U << 15)
#define MTK_DVFSRC_SW_REQ            0x00CU
#define MTK_DVFSRC_VCORE_SHIFT       4U
#define MTK_DVFSRC_VCORE_MASK        (7U << MTK_DVFSRC_VCORE_SHIFT)
#define MTK_DVFSRC_LEVEL             0xD44U
#define MTK_DVFSRC_TARGET            0xD48U
#define MTK_DVFSRC_OPP_COUNT         21U
#define MTK_SPM_DVFS_MISC            0x4ACU
#define MTK_SPM_DVFSRC_ENABLED       (1U << 4)
#define MTK_SPM_DVFS_FORCED          (1U << 2)
#define MTK_DVFSRC_READY_ADDRESS     0x43F7F8F4U
#define MTK_DVFSRC_READY_MAGIC       0x31534644U /* DFS1, see SPM0._CRS */

#endif
