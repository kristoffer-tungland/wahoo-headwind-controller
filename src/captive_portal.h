#pragma once

/* ============================================================
 * captive_portal.h — WiFi AP + HTTP config page + DNS redirect
 *
 * Call captive_portal_start() when no configuration is stored.
 * The function starts a soft-AP ("Headwind-Setup"), runs a DNS
 * responder that redirects all queries to the device, and serves
 * a mobile-friendly HTML configuration form.
 *
 * When the user submits the form the configuration is saved to
 * NVS and the device restarts.  captive_portal_start() never
 * returns normally.
 * ============================================================ */

/**
 * Start the captive portal.
 * Initialises WiFi in AP mode, launches a DNS task and an HTTP
 * server, then loops until the user saves the config (after which
 * the device restarts).
 *
 * NOTE: esp_netif_init() and esp_event_loop_create_default() must
 * have been called before invoking this function.
 */
void captive_portal_start(void);
