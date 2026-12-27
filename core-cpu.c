/*
 * Copyright (C) 2014-2020 Canonical, Ltd.
 * Copyright (C) 2021-2026 Colin Ian King.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 *
 */
#include "stress-ng.h"
#include "core-arch.h"
#include "core-asm-arm.h"
#include "core-asm-x86.h"
#include "core-builtin.h"
#include "core-cpu.h"
#include "core-target-clones.h"

#include <sched.h>

#if defined(XMMINTRIN_H)
#include <ximmintrin.h>
#endif

/*
 *  STRESS_CPU_X86_HAS()
 *	check if a CPU is a recognized x86 processor and has
 *	specific CPUID flags. The check is only performed once,
 *	subsequent checks return a cached value as the cpuid op
 *	can be relatively expensive.
 */
#define STRESS_CPU_X86_HAS(name, EAX, EBX, ECX, EDX, chk)		\
do {									\
	static bool tmp ## name ## _val = false;			\
	static bool tmp ## name ## _cached = false;			\
									\
	if (!tmp ## name ## _cached) {					\
		tmp ## name ## _cached = true;				\
									\
		if (UNLIKELY(stress_cpu_is_x86())) {			\
			uint32_t eax = EAX;				\
			uint32_t ebx = EBX;				\
			uint32_t ecx = ECX;				\
			uint32_t edx = EDX;				\
									\
			stress_asm_x86_cpuid(eax, ebx, ecx, edx);	\
			tmp ## name ## _val = chk;			\
		} else {						\
			tmp ## name ## _val = false;			\
		}							\
	}								\
	return tmp ## name ## _val;					\
} while (0)

#define X86_FP_DAZ		(0x0040UL)
#define X86_FP_FTZ		(0x8000UL)

	/* Name + dest reg */			/* Input -> Output */
#define CPUID_sse3_ECX		(1U << 0)	/* EAX=0x1 -> ECX */
#define CPUID_pclmulqdq_ECX	(1U << 1)	/* EAX=0x1 -> ECX */
#define CPUID_dtes64_ECX	(1U << 2)	/* EAX=0x1 -> ECX */
#define CPUID_monitor_ECX	(1U << 3)	/* EAX=0x1 -> ECX */
#define CPUID_ds_cpl_ECX	(1U << 4)	/* EAX=0x1 -> ECX */
#define CPUID_vmx_ECX		(1U << 5)	/* EAX=0x1 -> ECX */
#define CPUID_smx_ECX		(1U << 6)	/* EAX=0x1 -> ECX */
#define CPUID_est_ECX		(1U << 7)	/* EAX=0x1 -> ECX */
#define CPUID_tm2_ECX		(1U << 8)	/* EAX=0x1 -> ECX */
#define CPUID_ssse3_ECX		(1U << 9)	/* EAX=0x1 -> ECX */
#define CPUID_cnxt_id_ECX	(1U << 10)	/* EAX=0x1 -> ECX */
#define CPUID_sdbg_ECX		(1U << 11)	/* EAX=0x1 -> ECX */
#define CPUID_fma_ECX		(1U << 12)	/* EAX=0x1 -> ECX */
#define CPUID_cx16_ECX		(1U << 13)	/* EAX=0x1 -> ECX */
#define CPUID_xtpr_ECX		(1U << 14)	/* EAX=0x1 -> ECX */
#define CPUID_pdcm_ECX		(1U << 15)	/* EAX=0x1 -> ECX */
#define CPUID_pcid_ECX		(1U << 17)	/* EAX=0x1 -> ECX */
#define CPUID_dca_ECX		(1U << 18)	/* EAX=0x1 -> ECX */
#define CPUID_sse4_1_ECX	(1U << 19)	/* EAX=0x1 -> ECX */
#define CPUID_sse4_2_ECX	(1U << 20)	/* EAX=0x1 -> ECX */
#define CPUID_x2apic_ECX	(1U << 21)	/* EAX=0x1 -> ECX */
#define CPUID_movbe_ECX		(1U << 22)	/* EAX=0x1 -> ECX */
#define CPUID_popcnt_ECX	(1U << 23)	/* EAX=0x1 -> ECX */
#define CPUID_tsc_deadline_ECX	(1U << 24)	/* EAX=0x1 -> ECX */
#define CPUID_aes_ECX		(1U << 25)	/* EAX=0x1 -> ECX */
#define CPUID_xsave_ECX		(1U << 26)	/* EAX=0x1 -> ECX */
#define CPUID_osxsave_ECX	(1U << 27)	/* EAX=0x1 -> ECX */
#define CPUID_avx_ECX		(1U << 28)	/* EAX=0x1 -> ECX */
#define CPUID_f16c_ECX		(1U << 29)	/* EAX=0x1 -> ECX */
#define CPUID_rdrnd_ECX		(1U << 30)	/* EAX=0x1 -> ECX */

#define CPUID_fpu_EDX		(1U << 0)	/* EAX=0x1 -> EDX */
#define CPUID_vme_EDX		(1U << 1)	/* EAX=0x1 -> EDX */
#define CPUID_de_EDX		(1U << 2)	/* EAX=0x1 -> EDX */
#define CPUID_pse_EDX		(1U << 3)	/* EAX=0x1 -> EDX */
#define CPUID_tsc_EDX		(1U << 4)	/* EAX=0x1 -> EDX */
#define CPUID_msr_EDX		(1U << 5)	/* EAX=0x1 -> EDX */
#define CPUID_pae_EDX		(1U << 6)	/* EAX=0x1 -> EDX */
#define CPUID_mce_EDX		(1U << 7)	/* EAX=0x1 -> EDX */
#define CPUID_cx8_EDX		(1U << 8)	/* EAX=0x1 -> EDX */
#define CPUID_apic_EDX		(1U << 9)	/* EAX=0x1 -> EDX */
#define CPUID_sep_EDX		(1U << 11)	/* EAX=0x1 -> EDX */
#define CPUID_mtrr_EDX		(1U << 12)	/* EAX=0x1 -> EDX */
#define CPUID_pge_EDX		(1U << 13)	/* EAX=0x1 -> EDX */
#define CPUID_mca_EDX		(1U << 14)	/* EAX=0x1 -> EDX */
#define CPUID_cmov_EDX		(1U << 15)	/* EAX=0x1 -> EDX */
#define CPUID_pat_EDX		(1U << 16)	/* EAX=0x1 -> EDX */
#define CPUID_pse_36_EDX	(1U << 17)	/* EAX=0x1 -> EDX */
#define CPUID_psn_EDX		(1U << 18)	/* EAX=0x1 -> EDX */
#define CPUID_clfsh_EDX		(1U << 19)	/* EAX=0x1 -> EDX */
#define CPUID_ds_EDX		(1U << 21)	/* EAX=0x1 -> EDX */
#define CPUID_acpi_EDX		(1U << 22)	/* EAX=0x1 -> EDX */
#define CPUID_mmx_EDX		(1U << 23)	/* EAX=0x1 -> EDX */
#define CPUID_fxsr_EDX		(1U << 24)	/* EAX=0x1 -> EDX */
#define CPUID_sse_EDX		(1U << 25)	/* EAX=0x1 -> EDX */
#define CPUID_sse2_EDX		(1U << 26)	/* EAX=0x1 -> EDX */
#define CPUID_ss_EDX		(1U << 27)	/* EAX=0x1 -> EDX */
#define CPUID_htt_EDX		(1U << 28)	/* EAX=0x1 -> EDX */
#define CPUID_tm_EDX		(1U << 29)	/* EAX=0x1 -> EDX */
#define CPUID_ia64_EDX		(1U << 30)	/* EAX=0x1 -> EDX */
#define CPUID_pbe_EDX		(1U << 31)	/* EAX=0x1 -> EDX */

#define CPUID_fsgsbase_EBX	(1U << 0)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_sgx_EBX 		(1U << 2)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_bmi1_EBX		(1U << 3)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_hle_EBX 		(1U << 4)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx2_EBX		(1U << 5)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_smep_EBX 		(1U << 7)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_bmi2_EBX 		(1U << 8)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_erms_EBX 		(1U << 9)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_invpcid_EBX 	(1U << 10)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_rtm_EBX 		(1U << 11)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_pqm_EBX 		(1U << 12)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_mpx_EBX 		(1U << 14)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_pqe_EBX 		(1U << 15)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx512_f_EBX	(1U << 16)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx512_dq_EBX 	(1U << 17)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_rdseed_EBX	(1U << 18)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_adx_EBX 		(1U << 19)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_smap_EBX 		(1U << 20)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx512_ifma_EBX	(1U << 21)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_pcommit_EBX 	(1U << 22)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_clflushopt_EBX 	(1U << 23)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_clwb_EBX		(1U << 24)	/* EAX=0x7, ECX=0x0 -> EBX */
#define CPUID_intel_pt_EBX	(1U << 25)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx512_pf_EBX	(1U << 26)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx512_er_EBX	(1U << 27)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx512_cd_EBX	(1U << 28)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_sha_EBX		(1U << 29)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx512_bw_EBX	(1U << 30)	/* EAX=0x7, EXC=0x0 -> EBX */
#define CPUID_avx512_vl_EBX	(1U << 31)	/* EAX=0x7, EXC=0x0 -> EBX */

#define CPUID_prefetchwt1_ECX	(1U << 0)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_avx512_vbmi_ECX	(1U << 1)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_umip_ECX		(1U << 2)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_pku_ECX		(1U << 3)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_ospke_ECX		(1U << 4)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_waitpkg_ECX	(1U << 5)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_avx512_vbmi2_ECX	(1U << 6)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_cet_ss_ECX	(1U << 7)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_gfni_ECX		(1U << 8)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_vaes_ECX		(1U << 9)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_vclmulqdq_ECX	(1U << 10)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_avx512_vnni_ECX	(1U << 11)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_avx512_bitalg_ECX	(1U << 12)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_tme_en_ECX	(1U << 13)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_avx512_vpopcntdq_ECX (1U << 14)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_rdpid_ECX		(1U << 22)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_kl_ECX		(1U << 23)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_cldemote_ECX	(1U << 25)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_movdiri_ECX	(1U << 27)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_movdir64b_ECX	(1U << 28)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_enqcmd_ECX	(1U << 29)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_sgx_lc_ECX	(1U << 30)	/* EAX=0x7, ECX=0x0, -> ECX */
#define CPUID_pks_ECX		(1U << 31)	/* EAX=0x7, ECX=0x0, -> ECX */

#define CPUID_avx512_4vnniw_EDX	(1U << 2)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_avx512_4fmaps_EDX	(1U << 3)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_fsrm_EDX		(1U << 4)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_avx512_vp2intersect_EDX (1U << 8)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_srbds_ctrl_edx	(1U << 9)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_md_clear_EDX	(1U << 10)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_tsx_force_abort_EDX (1U << 13)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_serialize_EDX	(1U << 14)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_hybrid_EDX	(1U << 15)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_tsxldtrk_EDX	(1U << 16)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_pconfig_EDX	(1U << 18)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_lbr_EDX		(1U << 19)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_cet_ibt_EDX	(1U << 20)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_amx_bf16_EDX	(1U << 22)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_avx512_fp16_EDX	(1U << 23)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_amx_tile_EDX	(1U << 24)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_amx_int8_EDX	(1U << 25)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_ibrs_ibpb_EDX	(1U << 26)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_stip_EDX		(1U << 27)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_l1d_flush_EDX	(1U << 28)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_ia32_arch_cap_EDX	(1U << 29)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_ia32_core_cap_EDX	(1U << 30)	/* EAX=0x7, ECX=0x0, -> EDX */
#define CPUID_ssbd_EDX		(1U << 31)	/* EAX=0x7, ECX=0x0, -> EDX */

#define CPUID_sh512_EAX		(1U << 0)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_sm3_EAX		(1U << 1)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_sm4_EAX		(1U << 2)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_raio_int_EAX	(1U << 3)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_avx_vnni_EAX	(1U << 4)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_avx512_bf16_EAX	(1U << 5)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_lass_EAX		(1U << 6)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_compccxadd_EAX	(1U << 7)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_archperfmonext_EAX (1U << 8)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_fast_zero_rep_movsb_EAX (1U << 10) /* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_fast_short_rep_stosb_EAX (1U << 11) /* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_fast_short_rep_cmpsb_scasb_EAX (1U << 12)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_fred_EAX		(1U << 17)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_lkgs_EAX		(1U << 18)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_wrmsrns_EAX	(1U << 19)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_amx_fp16_EAX	(1U << 21)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_hreset_EAX	(1U << 22)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_avx_ifma_EAX	(1U << 23)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_lam_EAX		(1U << 26)	/* EAX=0x7, ECX=0x1, -> EAX */
#define CPUID_msrlist_EAX	(1U << 27)	/* EAX=0x7, ECX=0x1, -> EAX */

#define CPUID_tse_EBX		(1U << 1)	/* EAX=0x7, ECX=0x1, -> EBX */

#define CPUID_avx_vnni_int8_EDX	(1U << 4)	/* EAX=0x7, ECX=0x1, -> EDX */
#define CPUID_avx_ne_convert_EDX (1U << 5)	/* EAX=0x7, ECX=0x1, -> EDX */
#define CPUID_amx_complex_EDX	(1U << 8)	/* EAX=0x7, ECX=0x1, -> EDX */
#define CPUID_amx_vnni_int16_EDX (1U << 10)	/* EAX=0x7, ECX=0x1, -> EDX */
#define CPUID_prefetchi_EDX	(1U << 14)	/* EAX=0x7, ECX=0x1, -> EDX */
#define CPUID_uiret_uiif_from_rflags_EDX (1U << 17) /* EAX=0x7, ECX=0x1, -> EDX */
#define CPUID_cet_sss_EDX	(1U << 18)	/* EAX=0x7, ECX=0x1, -> EDX */
#define CPUID_avx10_EDX		(1U << 19)	/* EAX=0x7, ECX=0x1, -> EDX */
#define CPUID_apx_f_EDX		(1U << 21)	/* EAX=0x7, ECX=0x1, -> EDX */

#define CPUID_pfsd_EDX		(1U << 0)	/* EAX=0x7, ECX=0x2, -> EDX */
#define CPUID_ipred_dis_EDX	(1U << 1)	/* EAX=0x7, ECX=0x2, -> EDX */
#define CPUID_rrsba_ctrl_EDX	(1U << 2)	/* EAX=0x7, ECX=0x2, -> EDX */
#define CPUID_dppd_u_EDX	(1U << 3)	/* EAX=0x7, ECX=0x2, -> EDX */
#define CPUID_bhi_ctrl_EDX	(1U << 4)	/* EAX=0x7, ECX=0x2, -> EDX */
#define CPUID_mcdt_no_EDX	(1U << 5)	/* EAX=0x7, ECX=0x2, -> EDX */

#define CPUID_amd_fpu_EDX	(1U << 0)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_vme_EDX	(1U << 1)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_de_EDX	(1U << 2)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_pse_EDX	(1U << 3)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_tsc_EDX	(1U << 4)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_msr_EDX	(1U << 5)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_pae_EDX	(1U << 6)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_mce_EDX	(1U << 7)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_cx8_EDX	(1U << 8)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_apic_EDX	(1U << 9)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_syscall_k6_EDX (1U << 10)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_syscall_EDX	(1U << 11)	/* EAX=0x80000001 -> EDX */
#define CPUID_amd_mtrr_EDX	(1U << 12)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_pge_EDX	(1U << 13)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_mca_EDX	(1U << 14)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_cmov_EDX	(1U << 15)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_pat_EDX	(1U << 16)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_pse36_EDX	(1U << 17)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_ecc_EDX	(1U << 19)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_nx_EDX	(1U << 20)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_mmxext_EDX	(1U << 22)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_mmx_EDX	(1U << 23)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_fxsr_EDX	(1U << 24)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_fxsr_opt_EDX	(1U << 25)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_pdpe1ge_EDX	(1U << 26)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_rdtscp_EDX	(1U << 27)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_lm_EDX	(1U << 29)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_3dnowext_EDX	(1U << 30)	/* EAX=0800000001 -> EDX */
#define CPUID_amd_3dnow_EDX	(1U << 31)	/* EAX=0800000001 -> EDX */

#define CPUID_amd_lahf_lm_ECX	(1U << 0)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_cmp_legacy_ECX (1U << 1)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_svm_ECX	(1U << 2)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_extapic_ECX	(1U << 3)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_cr8_legacy_ECX (1U << 4)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_abm_lzcnt_ECX	(1U << 5)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_sse4a_ECX	(1U << 6)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_misalignsse_ECX (1U << 7)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_3dnowprefetch_ECX (1U << 8)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_osvw_ECX	(1U << 9)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_ibs_ECX	(1U << 10)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_xop_ECX	(1U << 11)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_skinit_ECX	(1U << 12)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_wdt_ECX	(1U << 13)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_lwp_ECX	(1U << 15)	/* EAX=0800000001 -> ECX */

#define CPUID_amd_fma4_ECX	(1U << 16)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_tce_ECX	(1U << 17)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_nodeid_msr_ECX (1U << 19)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_tbm_ECX	(1U << 21)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_topoext_ECX	(1U << 22)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_perfctr_core_ECX (1U << 23)	/* EAX=0800000001 -> ECX */

#define CPUID_amd_perfctr_nb_ECX (1U << 24)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_streamperfmon_ECX (1U << 25)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_dbx_ECX	(1U << 26)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_perftsc_ECX	(1U << 27)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_pcxl2i_ECX	(1U << 28)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_monitorx_ECX	(1U << 29)	/* EAX=0800000001 -> ECX */
#define CPUID_amd_addr_mask_ext_ECX (1U << 30)	/* EAX=0800000001 -> ECX */

#if defined(HAVE_SIGLONGJMP) &&	\
    defined(STRESS_ARCH_ARM) &&	\
    defined(HAVE_ASM_ARM_DMB_SY)
static sigjmp_buf jmp_env;

static void MLOCKED_TEXT NORETURN stress_cpu_sigill_handler(int signum)
{
	stress_signal_siglongjmp(signum, jmp_env, 1);
}

/*
 *  stress_arm_has_dmb_sy()
 *	check if ARM dmb_sy instruction is available
 */
bool stress_arm_has_dmb_sy(void)
{
	static struct sigaction act;
	static struct sigaction oldact;
	int ret;

	(void)shim_memset(&act, 0, sizeof(act));
	(void)shim_memset(&oldact, 0, sizeof(oldact));

	ret = sigsetjmp(jmp_env, 1);
	if (ret == 1) {
		/* SIGILL hit, assume dmb_sy opcode is illegal op */
		(void)sigaction(SIGILL, &oldact, &act);
		return false;
	}

	act.sa_handler = stress_cpu_sigill_handler;
        (void)sigemptyset(&act.sa_mask);
        act.sa_flags = SA_NOCLDSTOP;
	if (sigaction(SIGILL, &act, &oldact) < 0) {
		/* cannot do detection, assume false */
		return false;
	}

	stress_asm_arm_dmb_sy();
	(void)sigaction(SIGILL, &oldact, NULL);
	return true;
}
#else
bool stress_arm_has_dmb_sy(void)
{
	return false;
}
#endif

/*
 *  stress_cpu_is_x86_test()
 *	Intel x86 test
 */
static OPTIMIZE3 bool stress_cpu_is_x86_test(void)
{
#if defined(STRESS_ARCH_X86)
	/*
	 *  Kudos to https://en.wikipedia.org/wiki/CPUID
	 */
	static const char * const x86_id_str[] = {
		"AMD ISBETTER",		/* early engineering samples of AMD K5 processor */
		"AMDisbetter!",		/* early engineering samples of AMD K5 processor */
		"AuthenticAMD",		/* AMD */
		"CentaurHauls",		/* IDT WinChip/Centaur (Including some VIA and Zhaoxin CPUs) */
		"Compaq FX!32",		/* Compaq FX!32 */
		"ConnectixCPU",		/* Connectix Virtual PC (version 6 and lower) */
		"CyrixInstead",		/* Cyrix/early STMicroelectronics and IBM */
		"E2K MACHINE\0",	/* MCST Elbrus */
		"E8C-SWTX    ",		/* MCST Elbrus */
		"E8C-SWTX\0\0\0\0",	/* MCST Elbrus */
		"EL2S4       ",		/* MCST Elbrus */
		"EL2S4\0\0\0\0\0\0\0",	/* MCST Elbrus */
		"Elbrus-MCST ",		/* MCST Elbrus */
		"Elbrus-MCST\0",	/* MCST Elbrus */
		"EVOLUTIONARY",		/* EVOLUTIONARY (new lineage) */
		"Genuine  RDC",		/* RDC Semiconductor Co. Ltd. */
		"GenuineAO486",		/* ao486 CPU (old) */
		"GenuineIntel",		/* Intel */
		"GenuineIotel",		/* Intel (https://twitter.com/InstLatX64/status/1101230794364862464) */
		"GenuineTMx86",		/* Transmeta */
		"Geode by NSC",		/* National Semiconductor */
		"HygonGenuine",		/* Hygon */
		"Insignia 586",		/* Insignia RealPC and SoftWindows 98 */
		"MBE1C-PC    ",		/* MCST Elbrus */
		"MBE1C-PC\0\0\0\0",	/* MCST Elbrus */
		"MBE8C-PC v.2",		/* MCST Elbrus */
		"MONOCUB     ",		/* MCST Elbrus */
		"MONOCUB\0\0\0\0\0",	/* MCST Elbrus */
		"MicrosoftXTA",		/* Microsoft x86-to-ARM */
		"MiSTer AO486",		/* ao486 CPU */
		"Neko Project",		/* Neko Project II (PC-98 emulator) */
		"NexGenDriven",		/* NexGen */
		"PowerVM Lx86",		/* PowerVM Lx86 (x86 emulator for IBM POWER5/POWER6) */
		"RiseRiseRise",		/* Rise */
		"SiS SiS SiS ",		/* SiS */
		"TI CPU@Work ",		/* TI – 'Amazon' core – 'Dakota' P5-class chip */
		"TransmetaCPU",		/* Transmeta */
		"UMC UMC UMC ",		/* UMC */
		"VIA VIA VIA ",		/* VIA */
		"VirtualApple",		/* Newer versions of Apple Rosetta 2 */
		"Virtual CPU ",		/* Microsoft Virtual PC 7 */
		"Vortex86 SoC",		/* DM&P Vortex86 */
		"  Shanghai  ",		/* Zhaoxin */
	};

	/* Virtual CPUs */
	static const char * const x86_virt_id_str[] = {
		"___ NVMM ___",		/* NetBSD NVMM */
		" lrpepyh  vr",		/* Parallels */
		" QNXQVMBSQG ",		/* QNX Hypervisor */
		"ACRNACRNACRN",		/* Project ACRN */
		"bhyve bhyve ",		/* bhyve VM */
		"BHyVE BHyVE",		/* bhyve VM */
		"EVMMEVMMEVMM",		/* Intel KGT (Trusty) */
		"FEXIFEXIEMU\0",	/* FEX-Emu */
		"HAXMHAXMHAXM",		/* Intel HAXM */
		"Jailhouse\0\0\0",	/* Jailhouse */
		"KVMKVMKVM\0\0\0",	/* Linux KVM */
		"Linux KVM Hv",		/* Linux KVM Hyper-V emulation */
		"Microsoft Hv",		/* Microsoft Hyper-V or Windows Virtual PC */
		"Napocahv    ",		/* Bitdefender Napoca */
		"OpenBSDVMM58",		/* OpenBSD VMM */
		"prl hyperv  ",		/* Parallels */
		"SRESRESRESRE",		/* Lockheed Martin LMHS */
		"TCGTCGTCGTCG",		/* QEMU */
		"UnisysSpar64",		/* Unisys s-Par */
		"VBoxVBoxVBox",		/* VirtualBox */
		"VMwareVMware",		/* VMWare */
		"XenVMMXenVMM",		/* XEN HVM */
	};

	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
	size_t i;

	eax = 0;
	ebx = 0;
	ecx = 0;
	edx = 0;
	stress_asm_x86_cpuid(eax, ebx, ecx, edx);

	/* Intel CPU? */
	for (i = 0; i < SIZEOF_ARRAY(x86_id_str); i++) {
		const char *str = x86_id_str[i];

		if ((shim_memcmp(&ebx, str + 0, 4) == 0) &&
		    (shim_memcmp(&edx, str + 4, 4) == 0) &&
		    (shim_memcmp(&ecx, str + 8, 4) == 0)) {
			return true;
		}
	}

	/* Virtual machine? */
	eax = 0x40000000;
	ebx = 0;
	ecx = 0;
	edx = 0;
	stress_asm_x86_cpuid(eax, ebx, ecx, edx);
	for (i = 0; i < SIZEOF_ARRAY(x86_virt_id_str); i++) {
		const char *str = x86_virt_id_str[i];

		if ((shim_memcmp(&ebx, str + 0, 4) == 0) &&
		    (shim_memcmp(&edx, str + 4, 4) == 0) &&
		    (shim_memcmp(&ecx, str + 8, 4) == 0)) {
			return true;
		}
	}
#endif
	return false;
}

bool OPTIMIZE3 stress_cpu_is_x86(void)
{
	static bool stress_cpu_is_x86_val = false;
	static bool stress_cpu_is_x86_cached = false;

	if (!stress_cpu_is_x86_cached) {
		stress_cpu_is_x86_cached = true;
		stress_cpu_is_x86_val = stress_cpu_is_x86_test();
	}
	return stress_cpu_is_x86_val;
}

/*
 *  stress_cpu_x86_has_clflushopt()
 *	does x86 cpu support clflushopt?
 */
bool OPTIMIZE3 stress_cpu_x86_has_clflushopt(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ebx & CPUID_clflushopt_EBX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_clwb()
 *	does x86 cpu support clwb?
 */
bool OPTIMIZE3 stress_cpu_x86_has_clwb(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ebx & CPUID_clwb_EBX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_cldemote()
 *	does x86 cpu support cldemote?
 */
bool OPTIMIZE3 stress_cpu_x86_has_cldemote(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ecx & CPUID_cldemote_ECX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_prefetchwt1()
 *	does x86 cpu support prefetchwt1?
 */
bool OPTIMIZE3 stress_cpu_x86_has_prefetchwt1(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ecx & CPUID_prefetchwt1_ECX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_waitpkg()
 *	does x86 cpu support waitpkg?
 */
bool OPTIMIZE3 stress_cpu_x86_has_waitpkg(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ecx & CPUID_waitpkg_ECX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_rdseed()
 *	does x86 cpu support rdseed?
 */
bool OPTIMIZE3 stress_cpu_x86_has_rdseed(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ebx & CPUID_rdseed_EBX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_syscall()
 *	does x86 cpu support syscall?
 */
bool OPTIMIZE3 stress_cpu_x86_has_syscall(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x80000001, 0, 0, 0, !!(edx & CPUID_amd_syscall_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_lahf_lm()
 *	does x86 cpu support LAHFSAHF in long mode?
 */
bool OPTIMIZE3 stress_cpu_x86_has_lahf_lm(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x80000001, 0, 0, 0, !!(ecx & CPUID_amd_lahf_lm_ECX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_rdrand()
 *	does x86 cpu support rdrand?
 */
bool OPTIMIZE3 stress_cpu_x86_has_rdrand(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x1, 0, 0, 0, !!(ecx & CPUID_rdrnd_ECX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_tsc()
 *	does x86 cpu support tsc?
 */
bool OPTIMIZE3 stress_cpu_x86_has_tsc(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x1, 0, 0, 0, !!(edx & CPUID_tsc_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_rdtscp()
 *	does x86 cpu support rdtscp?
 */
bool OPTIMIZE3 stress_cpu_x86_has_rdtscp(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x80000001, 0, 0, 0, !!(edx & CPUID_amd_rdtscp_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_msr()
 *	does x86 cpu support MSRs?
 */
bool OPTIMIZE3 stress_cpu_x86_has_msr(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x1, 0, 0, 0, !!(edx & CPUID_msr_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_clfsh()
 *	does x86 cpu support clflush?
 */
bool OPTIMIZE3 stress_cpu_x86_has_clfsh(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x1, 0, 0, 0, !!(edx & CPUID_clfsh_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_mmx()
 *	does x86 cpu support mmx?
 */
bool OPTIMIZE3 stress_cpu_x86_has_mmx(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x1, 0, 0, 0, !!(edx & CPUID_mmx_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_sse()
 *	does x86 cpu support sse?
 */
bool OPTIMIZE3 stress_cpu_x86_has_sse(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x1, 0, 0, 0, !!(edx & CPUID_sse_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_sse2()
 *	does x86 cpu support sse?
 */
bool OPTIMIZE3 stress_cpu_x86_has_sse2(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x1, 0, 0, 0, !!(edx & CPUID_sse2_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_sse4_1()
 *	does x86 cpu support sse?
 */
bool OPTIMIZE3 stress_cpu_x86_has_sse4_1(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x1, 0, 0, 0, !!(ecx & CPUID_sse4_2_ECX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_serialize()
 *	does x86 cpu support serialize opcode?
 */
bool OPTIMIZE3 stress_cpu_x86_has_serialize(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(edx & CPUID_serialize_EDX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_avx_vnni()
 *	does x86 cpu support avx_vnni
 */
bool OPTIMIZE3 stress_cpu_x86_has_avx_vnni(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 1, 0, !!(eax & CPUID_avx_vnni_EAX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_avx512_vl()
 *	does x86 cpu support avx512_vl
 */
bool OPTIMIZE3 stress_cpu_x86_has_avx512_vl(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ebx & CPUID_avx512_vl_EBX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_avx512_vnni()
 *	does x86 cpu support avx512_vnni
 */
bool OPTIMIZE3 stress_cpu_x86_has_avx512_vnni(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ecx & CPUID_avx512_vnni_ECX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_avx512_bw()
 *	does x86 cpu support avx512_bw
 */
bool OPTIMIZE3 stress_cpu_x86_has_avx512_bw(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ebx & CPUID_avx512_bw_EBX));
#else
	return false;
#endif
}

/*
 *  stress_cpu_x86_has_movdiri()
 *	does x86 cpu support movdiri
 */
bool OPTIMIZE3 stress_cpu_x86_has_movdiri(void)
{
#if defined(STRESS_ARCH_X86)
	STRESS_CPU_X86_HAS(__func__, 0x7, 0, 0, 0, !!(ecx & CPUID_movdiri_ECX));
#else
	return false;
#endif
}

#if defined(STRESS_ARCH_X86)
/*
 *  stress_cpu_x86_dtlb_size_for_4k_pages()
 *	return largest data (or shared) TLB for 4K pages
 */
static void stress_cpu_x86_dtlb_size_for_4k_pages(
	const uint8_t descriptor,
	uint32_t *entries,
	uint8_t *level)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
	uint32_t levels;
	uint32_t max_levels;

	/* see https://www.felixcloutier.com/x86/cpuid#tbl-3-12 */
	switch (descriptor) {
	case 0xc0:
		*entries = 8;
		*level = 1;
		break;
	case 0x57:
	case 0xc2:
		*entries = 16;
		*level = 1;
		break;
	case 0x4f:
	case 0xa0:
		*entries = 32;
		*level = 1;
		break;
	case 0x51:
	case 0x03:
	case 0x50:
	case 0x5b:
	case 0xba:
		*entries = 64;
		*level = 1;
		break;
	case 0x5c:
	case 0xb3:
		*entries = 128;
		*level = 1;
		break;
	case 0x52:
	case 0x5d:
	case 0xb4:
		*entries = 256;
		*level = 1;
		break;
	case 0x64:
		*entries = 512;
		*level = 1;
		break;
	case 0xca:
		*entries = 512;
		*level = 2;
		break;
	case 0xc1:
		*entries = 1024;
		*level = 2;
		break;
	case 0xc3:
		*entries = 1536;
		*level = 2;
		break;
	case 0xfe:
		eax = 0x18;
		ebx = 0;
		ecx = 0;
		edx = 0;
		stress_asm_x86_cpuid(eax, ebx, ecx, edx);
		max_levels = eax;

		for (levels = 1; levels <= max_levels; levels++) {
			/*
			 * get Deterministic Address Translation
			 * Parameters for sub leaves
			 */
			eax = 0x18;
			ebx = 0;
			ecx = levels;
			edx = 0;
			stress_asm_x86_cpuid(eax, ebx, ecx, edx);
			if (ebx & 1) {
				/* 4K page */
				switch (edx & 0x1f) {
				case 0x01: /* Data TLB */
				case 0x03: /* Unified TLB */
				case 0x04: /* Load only TLB */
				case 0x05: /* Store only TLB */
					*level = (edx >> 5) & 0x7;
					/* Base TLB entries on number of sets */
					*entries = ecx;
					break;
				default:   /* Ignore ITLB etc */
					break;
				}
			}
		}
		break;
	default:
		break;
	}
}

/*
 *  stress_cpu_x86_dtlb_size_for_4k_pages_reg
 *	return largest data (or shared) TLB for 4K pages for given register
 * 	for all CPUs
 */
static void stress_cpu_x86_dtlb_size_for_4k_pages_reg(
	uint32_t reg,
	uint32_t *entries,
	uint8_t *level)
{
	int i;
#if defined(HAVE_SCHED_SETAFFINITY)
	uint32_t cpu;
	uint32_t cpus;
	cpu_set_t mask;
#endif

	if (reg == 0x80000000)
		return;

#if defined(HAVE_SCHED_SETAFFINITY)
	cpus = stress_cpus_configured_get();
#endif

	for (i = 0; i < 4; i++) {
		uint32_t new_entries = 0;
		uint8_t new_level = 0;

#if defined(HAVE_SCHED_SETAFFINITY)
		for (cpu = 0; cpu < cpus; cpu++) {
			CPU_ZERO(&mask);
			CPU_SET(cpu, &mask);

			(void)sched_setaffinity(0, sizeof(mask), &mask);
			stress_cpu_x86_dtlb_size_for_4k_pages(reg & 0xff, &new_entries, &new_level);
			if (new_entries > *entries) {
				*entries = new_entries;
				*level = new_level;
			}
		}
#else
		stress_cpu_x86_dtlb_size_for_4k_pages(reg & 0xff, &new_entries, &new_level);
		if (new_entries > *entries) {
			*entries = new_entries;
			*level = new_level;
		}
#endif
		reg >>= 8;
	}
#if defined(HAVE_SCHED_SETAFFINITY)
	CPU_ZERO(&mask);
	CPU_SET(0, &mask);
	(void)sched_setaffinity(0, sizeof(mask), &mask);
#endif
}
#endif

/*
 *  stress_cpu_x86_dtlb_entries()
 *
 */
void stress_cpu_x86_dtlb_entries(uint32_t *entries, uint8_t *level)
{
#if defined(STRESS_ARCH_X86)
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;

	*entries = 0;
	*level = 0;

	eax = 2;
	ebx = 0;
	ecx = 0;
	edx = 0;
	stress_asm_x86_cpuid(eax, ebx, ecx, edx);
	stress_cpu_x86_dtlb_size_for_4k_pages_reg(eax, entries, level);
	stress_cpu_x86_dtlb_size_for_4k_pages_reg(ebx, entries, level);
	stress_cpu_x86_dtlb_size_for_4k_pages_reg(ecx, entries, level);
	stress_cpu_x86_dtlb_size_for_4k_pages_reg(edx, entries, level);
#else
	(void)entries;
	(void)level;
#endif
}

/*
 *  stress_cpu_fp_subnormals_disable
 *     Floating Point subnormals can be expensive and require
 *     micro-ops from the Microcode Sequencer ROM. Disabling
 *     these makes FP ops faster but not strictly IEEE compliant.
 *     See https://en.wikipedia.org/wiki/Subnormal_number
 */
void OPTIMIZE3 stress_cpu_fp_subnormals_disable(void)
{
#if defined(STRESS_ARCH_X86) &&		\
    defined(HAVE_IMMINTRIN_H) &&	\
    defined(HAVE_MM_GETCSR) &&		\
    defined(HAVE_MM_SETCSR)
	if (stress_cpu_x86_has_sse())
		_mm_setcsr(_mm_getcsr() | (X86_FP_DAZ | X86_FP_FTZ));
#endif
}

/*
 *  stress_cpu_fp_subnormals_enable
 *     Floating Point subnormals can be expensive and require
 *     micro-ops from the Microcode Sequencer ROM. Enable them to
 *     be IEEE compliant and slower.
 */
void OPTIMIZE3 stress_cpu_fp_subnormals_enable(void)
{
#if defined(STRESS_ARCH_X86) &&		\
    defined(HAVE_IMMINTRIN_H) &&	\
    defined(HAVE_MM_GETCSR) &&		\
    defined(HAVE_MM_SETCSR)
	if (stress_cpu_x86_has_sse())
		_mm_setcsr(_mm_getcsr() & ~(X86_FP_DAZ | X86_FP_FTZ));
#endif
}

#if defined(STRESS_ARCH_X86) &&			\
    defined(HAVE_TARGET_CLONES) &&		\
    defined(HAVE_LD_WRAP_CPU_INDICATOR_INIT)

/*
 *  libgcc's CPU description. The resolvers GCC emits for target_clones
 *  call __cpu_indicator_init() and then compare __cpu_model.__cpu_subtype
 *  to pick an "arch=" clone. Layout is fixed by the libgcc ABI.
 */
struct __processor_model {
	unsigned int __cpu_vendor;
	unsigned int __cpu_type;
	unsigned int __cpu_subtype;
	unsigned int __cpu_features[1];
};

extern struct __processor_model __cpu_model;

extern void __real___cpu_indicator_init(void);

void __wrap___cpu_indicator_init(void);

/*
 *  __wrap___cpu_indicator_init()
 *	__builtin_cpu_is() picks an "arch=" clone on the family/model in
 *	__cpu_model alone, never checking that the clone's instructions can
 *	run. A CPU reporting an AVX-512 model without usable AVX-512 gets EVEX
 *	code and dies with SIGILL. AVX-512 goes missing when a hypervisor masks
 *	it, when firmware disables it, or when the kernel skips the xstate.
 *	Booting with clearcpuid=avx512f reproduces it.
 *
 *	Family 6 model 0x55 is the worst case. In
 *	gcc/common/config/i386/cpuinfo.h "case 0x55" AVX512BF16 selects Cooper
 *	Lake, AVX512VNNI selects Cascade Lake, anything else falls through to
 *	skylake-avx512. Those feature bits are xgetbv gated, the subtype is
 *	not, so masking steers the CPU onto the AVX-512 clone.
 *
 *	Clear the classification so no "arch=" clone matches and the feature
 *	clones or the default are used. Those resolve through
 *	__builtin_cpu_supports(), which libgcc gates on OSXSAVE plus xgetbv.
 *	Every other CPU keeps its clone.
 *
 *	Runs during ifunc relocation, before main() and before libc is up, so
 *	it touches nothing but __cpu_model.
 */
void __wrap___cpu_indicator_init(void)
{
	/* 0: not started, 1: in progress, 2: done */
	static volatile int state = 0;

	/*
	 * The builtins below can re-enter this wrapper; let those calls fall
	 * straight through, libgcc's own initialiser is idempotent.
	 */
	if (state != 0) {
		__real___cpu_indicator_init();
		return;
	}
	state = 1;

	__real___cpu_indicator_init();

	if (TARGET_CLONE_MODELS_CLAIM_AVX512 &&
	    !__builtin_cpu_supports("avx512f")) {
		__cpu_model.__cpu_type = 0;
		__cpu_model.__cpu_subtype = 0;
	}
	state = 2;
}

#endif
