/* radar_airlines.h — who flies it, from the callsign: an airline's callsign is its three-letter
 * ICAO designator and a flight number ("KLM43Y", "EZY12AB"), and the feed (adsb.lol) sends no
 * operator of its own. A table in flash: the airlines, cargo, business and air force operators
 * seen around the North Sea, and the big ones from further away. */
#pragma once

/* the operator's name, or NULL: not an airline callsign, or one the table doesn't have */
const char *ra_operator(const char *callsign);
/* for the tests: the table is sorted, without repeats (its first unsorted entry, -1: none) */
int ra_check(void);
