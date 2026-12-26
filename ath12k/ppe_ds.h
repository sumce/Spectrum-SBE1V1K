/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_WIFI7_PPE_DS_H
#define ATH12K_WIFI7_PPE_DS_H

struct ath12k_dp;
struct ath12k_base;
struct hal_srng;
struct ath12k;
struct ath12k_link_vif;
struct ath12k_link_sta;

#ifdef CPTCFG_ATH12K_PPE_DS_SUPPORT
void ath12k_wifi7_hal_ds_set_indices(struct ath12k_base *ab,
				    struct hal_srng *srng, u16 index);
void ath12k_wifi7_hal_ds_disable(struct ath12k_base *ab, struct hal_srng *srng);
int ath12k_wifi7_ds_stop(struct ath12k_dp *dp);
void ath12k_wifi7_ds_vif_remove(struct ath12k_link_vif *arvif,
			       bool before, bool deleted);
int ath12k_wifi7_ds_sta_state(struct ath12k *ar, struct ath12k_link_vif *arvif,
			     struct ath12k_link_sta *arsta, bool enable);
int ath12k_wifi7_ds_setup(struct ath12k_dp *dp);
int ath12k_wifi7_ds_cleanup(struct ath12k_dp *dp);
int ath12k_wifi7_ds_service(struct ath12k_dp *dp, int budget);
#else
static inline void ath12k_wifi7_ds_vif_remove(struct ath12k_link_vif *arvif,
					    bool before, bool deleted)
{
}

static inline int ath12k_wifi7_ds_stop(struct ath12k_dp *dp)
{
	return 0;
}

static inline int ath12k_wifi7_ds_sta_state(struct ath12k *ar,
					  struct ath12k_link_vif *arvif,
					  struct ath12k_link_sta *arsta, bool enable)
{
	return 0;
}

static inline int ath12k_wifi7_ds_setup(struct ath12k_dp *dp)
{
	return 0;
}

static inline int ath12k_wifi7_ds_cleanup(struct ath12k_dp *dp)
{
	return 0;
}

static inline int ath12k_wifi7_ds_service(struct ath12k_dp *dp, int budget)
{
	return 0;
}
#endif

#endif
