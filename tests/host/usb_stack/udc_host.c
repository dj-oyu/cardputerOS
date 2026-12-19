/* services/usb/udc.c, unmodified, with its gadget-side wrappers renamed to
 * real_cz_udc_*: contract.c sits between the gadget (gadget.c, msc.c) and
 * the dispatcher and checks the UDC contract of include/cz/usb_udc.h.   */
#define cz_udc_start         real_cz_udc_start
#define cz_udc_stop          real_cz_udc_stop
#define cz_udc_ep_enable     real_cz_udc_ep_enable
#define cz_udc_ep_disable    real_cz_udc_ep_disable
#define cz_udc_ep_queue      real_cz_udc_ep_queue
#define cz_udc_ep_dequeue    real_cz_udc_ep_dequeue
#define cz_udc_ep_set_halt   real_cz_udc_ep_set_halt
#define cz_udc_ep_is_halted  real_cz_udc_ep_is_halted
#define cz_udc_set_configured real_cz_udc_set_configured
#include "../../../services/usb/udc.c"
