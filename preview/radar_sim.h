/* radar_sim.h — made-up traffic for the web preview's radar (radar_sim.c) */
#pragma once
#include <stdint.h>
#include "radar/radar_map.h"
#include "radar/radar_model.h"

void sim_start(rm_t *m, const rmap_t *map, float range_nm, uint32_t now_ms);   /* the model is centred already */
int  sim_poll(uint32_t now_ms);           /* fly on to now, put everyone into the model: how many it holds */
void sim_range(float range_nm);           /* the scope's range: how far out the traffic goes */
void sim_recentre(void);                  /* after rm_centre: new traffic around the new centre */
