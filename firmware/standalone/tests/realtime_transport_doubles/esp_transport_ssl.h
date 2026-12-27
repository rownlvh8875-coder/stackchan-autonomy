#pragma once
#include <esp_err.h>
struct esp_transport;
using esp_transport_handle_t = esp_transport*;
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
enum esp_transport_session_ticket_operation_t {
  ESP_TRANSPORT_SESSION_TICKET_SAVE, ESP_TRANSPORT_SESSION_TICKET_USE
};
#endif
extern "C" {
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
esp_err_t esp_transport_ssl_session_ticket_operation(esp_transport_handle_t, esp_transport_session_ticket_operation_t);
#endif
void* esp_transport_get_error_handle(esp_transport_handle_t);
esp_transport_handle_t esp_transport_ssl_init();
void esp_transport_ssl_crt_bundle_attach(esp_transport_handle_t, esp_err_t (*)(void*));
int esp_transport_connect(esp_transport_handle_t, const char*, int, int);
int esp_transport_poll_read(esp_transport_handle_t, int);
int esp_transport_read(esp_transport_handle_t, char*, int, int);
int esp_transport_close(esp_transport_handle_t);
esp_err_t esp_transport_destroy(esp_transport_handle_t);
}
