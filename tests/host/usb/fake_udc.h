/* Packet-level fake USB device controller + bus for the host tests: the test
 * plays the PC (host controller), the code under test is services/usb. */
#pragma once
#include <cz/types.h>
#include <cz/usb_udc.h>

enum { FU_OK = 0, FU_STALL = -1, FU_NAK = -2, FU_BABBLE = -3, FU_ERR = -4 };

void fu_register(void);                  /* cz_udc_register_driver(&fake) */
int  fu_started(void);
void fu_reset(int speed);                /* bus reset */
void fu_disconnect(void);
void fu_suspend(bool on);
void fu_run(void);                       /* deliver pending completions  */
/* Control transfer; IN data goes to buf (*got bytes), OUT data comes from buf.
 * FU_OK = status stage ACKed, FU_STALL, FU_ERR (gadget broke the contract). */
int  fu_control(u8 type, u8 req, u16 value, u16 index, u16 length, void *buf, int *got);
/* Bulk transfers with packet semantics (short packet / ZLP ends a transfer). */
int  fu_bulk_out(u8 ep, const void *data, u32 len, u32 *accepted);
int  fu_bulk_in(u8 ep, void *buf, u32 max, u32 *got);
bool fu_halted(u8 ep);
u8   fu_address(void);
int  fu_configured(void);                /* set_configured() state */
u32  fu_contract_errors(void);           /* callbacks nested / IN halt with queued data ... */
