/**
 * @file nano_uart.cpp
 * @brief Линия к Nano: UART1, приём — GPIO32 (TEPP1), передача — GPIO33 (TEPP2)
 */
#include "nano_uart.h"
#include "ev_bridge.h"

#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include <string.h>

#define NANO_UART_NUM   UART_NUM_1
#define NANO_UART_TX    33          /* колодка P6, контакт 3 (TEPP2) */
#define NANO_UART_RX    32          /* колодка P6, контакт 2 (TEPP1) */
#define NANO_RX_BUF     2048
#define NANO_TX_BUF     1024

static const char *TAG = "nano_uart";

/* Принятое — мосту кусками: при 250000 бод 128 байт приходят за 5 мс */
static void rx_task(void *arg)
{
    (void)arg;
    uint8_t buf[128];
    for (;;) {
        int n = uart_read_bytes(NANO_UART_NUM, buf, sizeof(buf), pdMS_TO_TICKS(5));
        if (n > 0) ev_bridge_nano_bytes(buf, (size_t)n);
    }
}

void nano_uart_start(void)
{
    uart_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.baud_rate = (int)NANO_UART_BAUD;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    ESP_ERROR_CHECK(uart_driver_install(NANO_UART_NUM, NANO_RX_BUF, NANO_TX_BUF, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(NANO_UART_NUM, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(NANO_UART_NUM, NANO_UART_TX, NANO_UART_RX,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    xTaskCreate(rx_task, "nano_rx", 3072, NULL, 11, NULL);
    ESP_LOGI(TAG, "UART1 %u бод: приём GPIO%d, передача GPIO%d",
             (unsigned)NANO_UART_BAUD, NANO_UART_RX, NANO_UART_TX);
}

void nano_uart_write(const uint8_t *data, size_t len)
{
    uart_write_bytes(NANO_UART_NUM, data, len);
}
