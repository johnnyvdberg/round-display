/* radar_types.h — the names of aircraft types, by their ICAO designator (Doc 8643): the feed
 * (adsb.lol) sends only the designator ("B738", "E75L"), which the card spells out ("Boeing
 * 737-800", "Embraer 175"). A table in flash, the types seen around the North Sea and some. */
#pragma once

/* the type's name, or NULL if the table doesn't have it */
const char *rt_name(const char *icao);
/* for the tests: the table is sorted, without repeats (its first unsorted entry, -1: none) */
int rt_check(void);
