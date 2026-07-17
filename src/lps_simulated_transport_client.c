#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "shared_data.h"
#include "lps_shared.h"

LOG_MODULE_DECLARE(lps_hp, CONFIG_LPS_LOG_LEVEL);

bool lps_transport_init()
{
    return true;
}


bool lps_transport_shutdown()
{
    return true;
}

bool lps_transport_send_update(volatile lp_to_hp_shared_data_t *data) {
    LOG_DBG("Calling fake lps_transport_send_update()");

    char device_id[20];
    char payload[128];
    char topic[64];
    
    get_device_id(device_id, sizeof(device_id));
    get_json_message(payload, sizeof(payload), device_id, data);
    get_topic(topic, sizeof(topic), device_id);


    printf("  Publishing to topic: \"%s\"\n", topic);
    printf("    payload: \"%s\"\n", payload);

    //Give UART time to print it's stuff
    k_msleep(2000);
    
    if(data->hp_wake_count > 0 &&
       (data->hp_wake_count % 5 == 0)) {
	LOG_ERR("Returning false from lps_transport_send_update()");
	return false;
    }
    else {
	LOG_DBG("Returning true from lps_transport_send_update()");
	return true;
    }
}
