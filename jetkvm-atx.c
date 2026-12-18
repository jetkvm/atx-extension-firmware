#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "hardware/gpio.h"

#define BTN_RST_PIN 18
#define BTN_PWR_PIN 19
#define LED_HDD_PIN 20
#define LED_PWR_PIN 21

#define USB_BUF_SIZE 128
static char usb_buf[USB_BUF_SIZE];
static int usb_buf_pos = 0;

static void on_usb_line(const char *line)
{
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

static void poll_usb_rx(void)
{
    int ch;
    while ((ch = getchar_timeout_us(0)) != PICO_ERROR_TIMEOUT)
    {
        if (ch == '\r')
            continue;

        if (usb_buf_pos < USB_BUF_SIZE - 1)
            usb_buf[usb_buf_pos++] = (char)ch;

        if (ch == '\n' || usb_buf_pos >= USB_BUF_SIZE - 1)
        {
            usb_buf[usb_buf_pos] = '\0';
            on_usb_line(usb_buf);
            usb_buf_pos = 0;
        }
    }
}

int main()
{
    stdio_init_all();

    watchdog_enable(8388, true);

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

    bool btn_rst_state = false;
    bool btn_pwr_state = false;
    bool led_hdd_state = false;
    bool led_pwr_state = false;
    uint64_t last_update_sent = 0;
    uint64_t last_watchdog_reset = 0;
    char message[6];
    while (true)
    {
        poll_usb_rx();
        uint64_t now = time_us_64();

        bool new_led_hdd_state = gpio_get(LED_HDD_PIN);
        bool new_led_pwr_state = gpio_get(LED_PWR_PIN);
        bool new_btn_rst_state = gpio_get(BTN_RST_PIN);
        bool new_btn_pwr_state = gpio_get(BTN_PWR_PIN);

        bool states_changed = new_led_hdd_state != led_hdd_state ||
                              new_led_pwr_state != led_pwr_state ||
                              new_btn_rst_state != btn_rst_state ||
                              new_btn_pwr_state != btn_pwr_state;

        // if states changed or 1000ms passed since last update
        if (states_changed || (now - last_update_sent > 1000000))
        {
            snprintf(message, 6, "%d%d%d%d\n", new_led_hdd_state, new_led_pwr_state, new_btn_rst_state, new_btn_pwr_state);
            for (int i = 0; message[i] != '\0'; ++i)
                putchar_raw(message[i]);
            last_update_sent = now;

            led_hdd_state = new_led_hdd_state;
            led_pwr_state = new_led_pwr_state;
            btn_rst_state = new_btn_rst_state;
            btn_pwr_state = new_btn_pwr_state;
        }

        if (now - last_watchdog_reset > 1000000)
        {
            watchdog_update();
            last_watchdog_reset = now;
        }

        sleep_ms(10);
    }
}
