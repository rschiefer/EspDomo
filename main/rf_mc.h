#pragma once
/* Manchester-coded OOK (as rtl_433's OOK_PULSE_MANCHESTER_ZEROBIT sends it: Oregon Scientific,
 * Ambient Weather F007TH, Cotech / SwitchDoc / Sainlogic weather stations and others): every bit is
 * two half-bits, so carrier pulses and gaps are one or two half-bits long. A fall in the middle of a
 * bit (carrier then gap, "10") is a 1, a rise ("01") a 0, as rtl_433 reads them. */
#include <stdbool.h>
#include <stdint.h>

/* whether two pulse widths and two gap widths look like Manchester: about one and two half-bits each
 * way, the same half-bit both ways (30% slack); *unit gets the half-bit in microseconds */
bool rf_mc_looks(int hi_short, int hi_long, int lo_short, int lo_long, int *unit);

/* decode pulses (+ carrier on, - off, microseconds) with half-bit `unit`. A gap longer than row_gap
 * ends a row; so does a broken pair (two equal half-bits), after which it lines up again. Writes 0/1,
 * and 2 between rows, into bits (at most max); returns how many it wrote. */
int rf_mc_decode(const int16_t *p, int np, int unit, int row_gap, uint8_t *bits, int max);
