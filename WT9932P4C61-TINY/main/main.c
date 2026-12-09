/** @file main.c
 *  @brief Factory firmware entry for the P4 host on WT9932P4C61-TINY.
 */
#include "wifi.h"

void app_main(void)
{
    factory_p4_run(&factory_c61_radio);
}
