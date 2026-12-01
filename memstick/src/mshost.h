/* mshost.h - what the Memory Stick protocol (mscard.c) needs from a host
 * controller: power, the bus mode, and one TPC (transfer protocol command)
 * at a time. r592.c implements it for the Ricoh R5C592; another controller
 * would be a new file implementing these, with mscard.c unchanged. */
#ifndef MSHOST_H
#define MSHOST_H
#include "ms.h"

void msh_start(ms_host *h);             /* quiesce: no DMA, no interrupts, card power off */
int  msh_present(ms_host *h);           /* a card is in */
void msh_power_off(ms_host *h);
void msh_power_on(ms_host *h);          /* power cycled, card reset, serial (1-bit) bus */
void msh_mode(ms_host *h, int parallel);    /* the host side of the bus mode; h->d.parallel is the card's */
/* One TPC: write TPCs send out[len], read TPCs fill in[len]. With need_int
 * in parallel mode the card's INT byte (MS_INT_*) comes back in *int_reg.
 * MS_OK, MS_ENOCARD, MS_ERANGE, MS_EFIFO, MS_EIO or MS_ETIMEOUT. */
int  msh_tpc(ms_host *h, unsigned code, const u8 *out, u8 *in, unsigned len, int need_int, u8 *int_reg);

#endif
