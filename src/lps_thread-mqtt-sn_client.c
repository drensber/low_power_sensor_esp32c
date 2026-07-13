#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/mqtt_sn.h>

#include <zephyr/net/openthread.h>
#include <zephyr/sys/util.h> 
#include <openthread/thread.h>
#include <openthread/ip6.h>

#include "lps_shared.h"


LOG_MODULE_DECLARE(lps_hp, CONFIG_LPS_LOG_LEVEL);

/* Global MQTT-SN Buffers and Structs */
static uint8_t mqtt_sn_tx_buf[512];
static uint8_t mqtt_sn_rx_buf[512];
static struct mqtt_sn_client sn_client;
static struct mqtt_sn_transport_udp sn_transport;

static volatile bool is_mqtt_sn_connected = false;
volatile lp_to_hp_shared_data_t *sensor_data;

/* Zephyr 4.4 strictly requires an event callback */
static void mqtt_sn_evt_cb(struct mqtt_sn_client *client, const struct mqtt_sn_evt *evt)
{
    switch (evt->type) {
        case MQTT_SN_EVT_CONNECTED:
            LOG_DBG("MQTT-SN Event: CONNECTED");
	    is_mqtt_sn_connected = true;
            break;
        case MQTT_SN_EVT_DISCONNECTED:
            LOG_DBG("MQTT-SN Event: DISCONNECTED");
	    is_mqtt_sn_connected = false;
            break;
        default:
            break;
    }
}


/* Blocks until the OpenThread stack successfully attaches to the mesh.
 * Returns true if attached, false if it times out.
 */
static bool wait_for_thread_mesh(uint32_t timeout_ms) {
    otInstance *instance = openthread_get_default_instance();
    if (!instance) {
        LOG_ERR("OpenThread instance not initialized.");
        return false;
    }

    LOG_DBG("Waiting for OpenThread mesh attachment...");
    
    uint32_t elapsed = 0;
    while (elapsed < timeout_ms) {
        otDeviceRole role = otThreadGetDeviceRole(instance);
        
        /* A Sleepy End Device will attach as a CHILD */
        if (role == OT_DEVICE_ROLE_CHILD || 
            role == OT_DEVICE_ROLE_ROUTER || 
            role == OT_DEVICE_ROLE_LEADER) {
            LOG_DBG("Attached to mesh! Role: %d", role);
            return true;
        }
        
        k_msleep(100);
        elapsed += 100;
    }
    
    LOG_DBG("Timeout waiting for mesh attachment.");
    return false;
}

static void pump_mqtt_sn_socket(struct mqtt_sn_transport_udp *transport, 
                                struct mqtt_sn_client *client, 
                                int timeout_ms,
                                volatile bool *exit_condition)
{
    struct zsock_pollfd fds[1] = {
        { .fd = transport->sock, .events = ZSOCK_POLLIN, .revents = 0 }
    };

    int time_left = timeout_ms;
    while (time_left > 0) {
        /* Early exit: Break immediately if the target state is reached */
        if (exit_condition && *exit_condition) {
            break;
        }
        
        if (zsock_poll(fds, 1, 100) > 0) {
            mqtt_sn_input(client);
        }
        time_left -= 100;
    }
}

bool lps_transport_init()
{
    return true;
}

bool lps_transport_shutdown()
{

    return true;
}

bool lps_transport_send_update(volatile lp_to_hp_shared_data_t *sensor_data) 
{
    bool successful_publish = false;
    static bool is_net_initialized = false;

    otInstance *ot = openthread_get_default_instance();
    
    char device_id[20];
    char payload[128];
    char topic[64];
    
    static struct mqtt_sn_data pub_data;
    static struct mqtt_sn_data pub_topic;
    
    get_device_id(device_id, sizeof(device_id));
    get_json_message(payload, sizeof(payload), device_id, sensor_data);
    get_topic(topic, sizeof(topic), device_id);
    
    pub_data.data = (uint8_t *)payload;
    pub_data.size = strlen(payload);

    pub_topic.data = (uint8_t *)topic;
    pub_topic.size = strlen(topic);

    /* One-time initialization — runs exactly once across all wake cycles.
     * mqtt_sn_client_init calls transport->init() which opens the UDP socket
     * and allocates a gateway slab entry. Keeping this here means exactly
     * one socket and one gateway slot are used for the lifetime of the device. */
    if (!is_net_initialized) {
        LOG_DBG("--- One-time MQTT-SN init ---");

        struct sockaddr_in6 mcast_addr = {0};
        mcast_addr.sin6_family = AF_INET6;
        mcast_addr.sin6_port = htons(0);
        zsock_inet_pton(AF_INET6, "ff03::1", &mcast_addr.sin6_addr);

        if (mqtt_sn_transport_udp_init(&sn_transport,
                (struct sockaddr *)&mcast_addr, sizeof(mcast_addr)) < 0) {
            LOG_ERR("transport_udp_init failed");
            return false;
        }

        struct mqtt_sn_data client_id = MQTT_SN_DATA_STRING_LITERAL("esp32c6_sensor");
        if (mqtt_sn_client_init(&sn_client, &client_id, &sn_transport.tp, mqtt_sn_evt_cb,
                mqtt_sn_tx_buf, sizeof(mqtt_sn_tx_buf),
                mqtt_sn_rx_buf, sizeof(mqtt_sn_rx_buf)) < 0) {
            LOG_ERR("client_init failed");
            return false;
        }

        struct sockaddr_in6 gw_addr = {0};
        gw_addr.sin6_family = AF_INET6;
        gw_addr.sin6_port = htons(CONFIG_LPS_MQTT_BROKER_PORT);
        zsock_inet_pton(AF_INET6, CONFIG_LPS_MQTT_BROKER_ADDR, &gw_addr.sin6_addr);
        struct mqtt_sn_data gw_addr_data = {
            .data = (const uint8_t *)&gw_addr, .size = sizeof(gw_addr)
        };
        mqtt_sn_add_gw(&sn_client, 1, gw_addr_data);

        is_net_initialized = true;
    }


    LOG_DBG("Waiting for Thread mesh...");
    if (!wait_for_thread_mesh(30000)) {
        LOG_ERR("Never connected to mesh");
        return false;
    }

    if (ot != NULL) {
        otLinkSetPollPeriod(ot, 150);
    }

    /* Connect */
    LOG_DBG("--- Connecting ---");
    is_mqtt_sn_connected = false;
    int retries = 3;

    while (retries > 0 && !is_mqtt_sn_connected) {
        /* On retries (not the first attempt), call disconnect first.
         * This resets the client state machine cleanly so mqtt_sn_connect
         * is not called while still in CONNECTING state from the prior attempt. */
        if (retries < 3) {
            mqtt_sn_disconnect(&sn_client);
            pump_mqtt_sn_socket(&sn_transport, &sn_client, 200, NULL);
        }

        LOG_DBG("Sending MQTT-SN CONNECT (Attempt %d)...", 4 - retries);
        int err = mqtt_sn_connect(&sn_client, false, true);
        if (err != 0) {
            LOG_WRN("Connect API returned %d, waiting...", err);
            k_msleep(1000);
            retries--;
            continue;
        }

        /* 12 s window: Thread Address Query through a mesh router takes
         * 3-8 s; this gives solid margin while keeping the budget reasonable. */
        pump_mqtt_sn_socket(&sn_transport, &sn_client,
			    12000, &is_mqtt_sn_connected);

        if (!is_mqtt_sn_connected) {
            LOG_WRN("Timeout waiting for CONNACK. Retrying...");
            retries--;
        }
    }

    if (!is_mqtt_sn_connected) {
        LOG_ERR("Failed to connect after retries.");
        if (ot != NULL) {
	    otLinkSetPollPeriod(ot, 0);
	}
        return false;
    }

    /* Publish with QoS 1 */
    LOG_DBG("--- Registering & Publishing (QoS 1) ---");
    if (mqtt_sn_publish(&sn_client, MQTT_SN_QOS_1, &pub_topic, false, &pub_data) != 0) {
        LOG_ERR("Publish API failed.");
    } else {
        int ack_timeout_ms = 20000;
        while (ack_timeout_ms > 0) {
            pump_mqtt_sn_socket(&sn_transport, &sn_client, 250, NULL);
            if (sys_slist_is_empty(&sn_client.publish)) {
                LOG_DBG("PUBACK received! Publish confirmed.");
                successful_publish = true;
                break;
            }
            ack_timeout_ms -= 250;
        }
        if (!successful_publish) {
            LOG_ERR("Timeout waiting for PUBACK.");
        }
    }

    /* Disconnect */
    LOG_DBG("--- Disconnecting ---");
    mqtt_sn_disconnect(&sn_client);
    pump_mqtt_sn_socket(&sn_transport, &sn_client, 500, NULL);

    if (ot != NULL) {
        otLinkSetPollPeriod(ot, 0);
    }

    return successful_publish;
}
