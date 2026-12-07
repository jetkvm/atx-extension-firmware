#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include <hardware/pll.h>

#define DEBUG_LOG 0

#if DEBUG_LOG
#define DBG_PRINTF(...) printf(__VA_ARGS__)
#else
#define DBG_PRINTF(...) ((void)0)
#endif

#define UART_ID uart0
#define UART_IRQ (UART_ID == uart0 ? UART0_IRQ : UART1_IRQ)
#define BAUD_RATE 115200
#if DEBUG_LOG
// USB needs 48 MHz system clock
#define MY_SYS_CLK_KHZ 48000
#else
#define MY_SYS_CLK_KHZ 24000
#endif

#define UART_TX_PIN 16
#define UART_RX_PIN 17
#define BTN_RST_PIN 18
#define BTN_PWR_PIN 19
#define LED_HDD_PIN 20
#define LED_PWR_PIN 21

#define LED_IRQ_MASK (GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL)
#define MIN_SEND_INTERVAL_US 10000 // Max 1 UART message every 10 ms
#define MAX_SEND_INTERVAL_US 1000000 // At least 1 UART message every 1 s

#define UART_BUF_SIZE 128
static char uart_buf[UART_BUF_SIZE];
static int uart_buf_pos = 0;

static volatile bool wake_flag = true;

static void on_uart_line(const char *line)
{
    DBG_PRINTF("UART LINE: %s\n", line);
    if (strcmp(line, "BTN_RST_ON\n") == 0)
    {
        gpio_put(BTN_RST_PIN, 1);
    }
    else if (strcmp(line, "BTN_RST_OFF\n") == 0)
    {
        gpio_put(BTN_RST_PIN, 0);
    }
    else if (strcmp(line, "BTN_PWR_ON\n") == 0)
    {
        gpio_put(BTN_PWR_PIN, 1);
    }
    else if (strcmp(line, "BTN_PWR_OFF\n") == 0)
    {
        gpio_put(BTN_PWR_PIN, 0);
    }
}

static void on_uart_rx(void)
{
    while (uart_is_readable(UART_ID))
    {
        char ch = uart_getc(UART_ID);

        if (uart_buf_pos < UART_BUF_SIZE - 1)
        {
            uart_buf[uart_buf_pos++] = ch;
        }

        if (ch == '\n' || uart_buf_pos >= UART_BUF_SIZE - 1)
        {
            uart_buf[uart_buf_pos] = '\0';
            on_uart_line(uart_buf);
            uart_buf_pos = 0;
        }
    }
    wake_flag = true;
}

static void on_gpio_irq(uint gpio, uint32_t events)
{
    (void)events;

    // Disable interrupt for the pin that changed
    gpio_set_irq_enabled(gpio, LED_IRQ_MASK, false);

    wake_flag = true;
}

static bool on_heartbeat_timer(repeating_timer_t *rt)
{
    (void)rt;
    wake_flag = true;
    return true;
}

int main(void)
{
    set_sys_clock_khz(MY_SYS_CLK_KHZ, true);

#if DEBUG_LOG
    stdio_init_all();
#else
    // 1. Stop clocks driven by pll_usb
    clock_stop(clk_usb);
    clock_stop(clk_adc);

    // 2. Power down the USB PLL
    // ensure PICO_CLOCK_ADJUST_PERI_CLOCK_WITH_SYS_CLOCK is set if set_sys_clock_khz is called
    pll_deinit(pll_usb);
#endif

    if (watchdog_caused_reboot())
    {
        DBG_PRINTF("Rebooted by Watchdog!\n");
    }

    watchdog_enable(8388, true);

    gpio_set_function(UART_TX_PIN, UART_FUNCSEL_NUM(UART_ID, UART_TX_PIN));
    gpio_set_function(UART_RX_PIN, UART_FUNCSEL_NUM(UART_ID, UART_RX_PIN));

    uart_init(UART_ID, BAUD_RATE);
    uart_set_hw_flow(UART_ID, false, false);
    uart_set_format(UART_ID, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(UART_ID, true);

    irq_set_exclusive_handler(UART_IRQ, on_uart_rx);
    irq_set_enabled(UART_IRQ, true);
    uart_set_irq_enables(UART_ID, true, false);

    gpio_init(BTN_RST_PIN);
    gpio_set_dir(BTN_RST_PIN, GPIO_OUT);
    gpio_put(BTN_RST_PIN, 0);

    gpio_init(BTN_PWR_PIN);
    gpio_set_dir(BTN_PWR_PIN, GPIO_OUT);
    gpio_put(BTN_PWR_PIN, 0);

    gpio_init(LED_HDD_PIN);
    gpio_pull_up(LED_HDD_PIN);
    gpio_set_dir(LED_HDD_PIN, GPIO_IN);

    gpio_init(LED_PWR_PIN);
    gpio_pull_up(LED_PWR_PIN);
    gpio_set_dir(LED_PWR_PIN, GPIO_IN);

    gpio_set_irq_enabled_with_callback(LED_HDD_PIN, LED_IRQ_MASK, true, &on_gpio_irq);
    gpio_set_irq_enabled(LED_PWR_PIN, LED_IRQ_MASK, true);

    repeating_timer_t heartbeat_timer;
    add_repeating_timer_ms(MIN_SEND_INTERVAL_US / 1000, on_heartbeat_timer, NULL, &heartbeat_timer);

    bool btn_rst_state = false;
    bool btn_pwr_state = false;
    bool led_hdd_state = false;
    bool led_pwr_state = false;
    uint64_t last_update_sent = 0;
    uint64_t next_watchdog_reset = 0;
    char message[6];

    while (true)
    {
        uint32_t save = save_and_disable_interrupts();
        while (!wake_flag)
        {
            __wfi();
            restore_interrupts(save);
            save = save_and_disable_interrupts();
        }
        wake_flag = false;
        restore_interrupts(save);

        uint64_t now = time_us_64();

        bool new_led_hdd_state = gpio_get(LED_HDD_PIN);
        bool new_led_pwr_state = gpio_get(LED_PWR_PIN);
        bool new_btn_rst_state = gpio_get(BTN_RST_PIN);
        bool new_btn_pwr_state = gpio_get(BTN_PWR_PIN);

        // printf("LED_HDD_PIN: %d\n", new_led_hdd_state);
        // printf("LED_PWR_PIN: %d\n", new_led_pwr_state);

        bool states_changed = (new_led_hdd_state != led_hdd_state) ||
                              (new_led_pwr_state != led_pwr_state) ||
                              (new_btn_rst_state != btn_rst_state) ||
                              (new_btn_pwr_state != btn_pwr_state);

        // if states changed or 1000ms passed since last update
        bool update_due = states_changed || (now - last_update_sent >= MAX_SEND_INTERVAL_US);

        if (update_due && (now - last_update_sent >= MIN_SEND_INTERVAL_US))
        {
            snprintf(message, sizeof(message), "%d%d%d%d\n",
                     new_led_hdd_state, new_led_pwr_state,
                     new_btn_rst_state, new_btn_pwr_state);
            uart_puts(UART_ID, message);
            last_update_sent = now;
            DBG_PRINTF("Sent at %llu: %s", now, message);

            led_hdd_state = new_led_hdd_state;
            led_pwr_state = new_led_pwr_state;
            btn_rst_state = new_btn_rst_state;
            btn_pwr_state = new_btn_pwr_state;

            gpio_set_irq_enabled(LED_HDD_PIN, LED_IRQ_MASK, true);
            gpio_set_irq_enabled(LED_PWR_PIN, LED_IRQ_MASK, true);
        }

        if (now > next_watchdog_reset)
        {
            watchdog_update();
            next_watchdog_reset = now + 1000000;
        }
    }
}