/* Host fault-injection harness. These mocks do not model electrical timing. */
#include "mock_api.h"
#include "opal_tools.h"

static int levels[49], modes[49];
static int remove_error, delete_error, reset_fail_gpio = -1;
static int writes, probes, probe_error, stop_count, stop_idle, pwm_gpio;
static int mock_bus, mock_device;
static int uart_delete_error, uart_pin_error, uart_rx_count, uart_tx_allowance;
static bool uart_installed;
static uint32_t uart_rate, pwm_rate;
static int uart_rate_error;
static uint8_t uart_rx_byte, uart_out[OPAL_UART_SEND_MAX];
static unsigned uart_out_size;
static int uart_event_type = -1;

const char *esp_err_to_name(esp_err_t err) { (void)err; return "mock"; }
esp_err_t gpio_reset_pin(gpio_num_t gpio)
{
    if (gpio == reset_fail_gpio) return ESP_FAIL;
    modes[gpio] = 0;
    return ESP_OK;
}
esp_err_t gpio_set_pull_mode(gpio_num_t gpio, int mode) { (void)gpio; (void)mode; return ESP_OK; }
esp_err_t gpio_set_direction(gpio_num_t gpio, int mode) { modes[gpio] = mode; return ESP_OK; }
esp_err_t gpio_set_level(gpio_num_t gpio, int high) { levels[gpio] = high; return ESP_OK; }
int gpio_get_level(gpio_num_t gpio) { return levels[gpio]; }
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *config, i2c_master_bus_handle_t *handle)
{
    modes[config->sda_io_num] = 4;
    modes[config->scl_io_num] = 4;
    *handle = &mock_bus;
    return ESP_OK;
}
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t handle) { (void)handle; return delete_error; }
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t handle) { (void)handle; return remove_error; }
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t handle, const i2c_device_config_t *config,
                                   i2c_master_dev_handle_t *ret)
{
    (void)handle; (void)config; *ret = &mock_device; return ESP_OK;
}
esp_err_t i2c_master_probe(i2c_master_bus_handle_t handle, uint16_t address, int timeout)
{
    (void)handle; (void)address; (void)timeout; ++probes; return probe_error;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t handle, const uint8_t *out,
                                     size_t out_size, uint8_t *in, size_t in_size, int timeout)
{
    (void)handle; (void)out; (void)out_size; (void)in_size; (void)timeout;
    ++writes; *in = 0xA5; return ESP_OK;
}
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t handle, const uint8_t *bytes, size_t length, int timeout)
{
    (void)handle; (void)bytes; (void)length; (void)timeout; ++writes; return ESP_OK;
}
esp_err_t ledc_stop(int mode, int channel, int idle)
{
    (void)mode; (void)channel; ++stop_count; stop_idle = idle; levels[pwm_gpio] = idle; return ESP_OK;
}
unsigned ledc_find_suitable_duty_resolution(uint32_t source, uint32_t hz)
{
    (void)source; (void)hz; return 10;
}
esp_err_t ledc_timer_config(const ledc_timer_config_t *config)
{
    pwm_rate = config->freq_hz == 2345U ? 2344U : config->freq_hz;
    return ESP_OK;
}
esp_err_t ledc_channel_config(const ledc_channel_config_t *config)
{
    pwm_gpio = config->gpio_num; modes[pwm_gpio] = 2; return ESP_OK;
}
uint32_t ledc_get_freq(int mode, int timer) { (void)mode; (void)timer; return pwm_rate; }

bool uart_is_driver_installed(int port) { return port == 1 && uart_installed; }
esp_err_t uart_driver_install(int port, int rx, int tx, int count, QueueHandle_t *queue, int flags)
{
    (void)flags;
    if (uart_installed || port != 1 || rx != 2048 || tx || count != 16) return ESP_FAIL;
    uart_installed = true;
    *queue = &mock_device;
    return ESP_OK;
}
esp_err_t uart_driver_delete(int port)
{
    if (port != 1) return ESP_FAIL;
    if (!uart_delete_error) uart_installed = false;
    return uart_delete_error;
}
esp_err_t uart_param_config(int port, const uart_config_t *config)
{
    if (port != 1 || !config || config->baud_rate <= 0) return ESP_FAIL;
    uart_rate = (uint32_t)config->baud_rate;
    return ESP_OK;
}
esp_err_t uart_get_baudrate(int port, uint32_t *rate)
{
    if (port != 1 || !rate || !uart_installed) return ESP_FAIL;
    *rate = uart_rate == 1234 ? 1235U : uart_rate;
    return uart_rate_error;
}
esp_err_t uart_set_pin(int port, int tx, int rx, int rts, int cts)
{
    if (port != 1 || tx != 42 || rx != 41 || rts != -1 || cts != -1) return ESP_FAIL;
    modes[tx] = 6;
    modes[rx] = 6;
    return uart_pin_error;
}
int uart_read_bytes(int port, void *buf, uint32_t length, int wait)
{
    if (port != 1 || wait || !uart_installed) return -1;
    int count = uart_rx_count < (int)length ? uart_rx_count : (int)length;
    for (int i = 0; i < count; ++i) ((uint8_t *)buf)[i] = uart_rx_byte++;
    uart_rx_count -= count;
    return count;
}
int uart_tx_chars(int port, const char *buf, uint32_t length)
{
    if (port != 1 || !uart_installed || uart_out_size + length > sizeof(uart_out)) return -1;
    int count = uart_tx_allowance < (int)length ? uart_tx_allowance : (int)length;
    for (int i = 0; i < count; ++i) uart_out[uart_out_size++] = (uint8_t)buf[i];
    return count;
}
int xQueueReceive(QueueHandle_t queue, uart_event_t *event, int wait)
{
    if (queue != &mock_device || wait || uart_event_type < 0) return 0;
    event->type = uart_event_type;
    uart_event_type = -1;
    return pdTRUE;
}

#define CHECK(expression) do { if (!(expression)) return __LINE__; } while (0)

int run_tools_cases(void)
{
    opal_tools_status_t s;
    uint8_t value = 0;
    levels[46] = 1;
    opal_tools_init(false);
    CHECK(opal_tools_i2c_open(1, 6, 100000) == ESP_OK);
    CHECK(opal_tools_i2c_read(0x40, 0, &value) == ESP_OK && value == 0xA5);

    /* Diagnostic insertion must leave the established I2C bus intact. A
     * manual SD session cannot claim pads until the tool is explicitly released. */
    levels[46] = 0;
    opal_tools_poll(true);
    opal_tools_get_status(&s);
    CHECK(s.card_present && !s.tf_in_use && !s.i2c_faulted && s.i2c_scl == 6);
    CHECK(opal_tools_i2c_read(0x40, 0, &value) == ESP_OK);
    CHECK(opal_tools_set_tf_in_use(true) == ESP_ERR_INVALID_STATE);
    /* An explicit release failure detaches both pads and quarantines the bus. */
    remove_error = ESP_FAIL;
    CHECK(opal_tools_release_all() == ESP_FAIL);
    opal_tools_get_status(&s);
    CHECK(s.i2c_faulted && s.card_present && s.last_error == ESP_FAIL);
    CHECK(modes[42] == GPIO_MODE_INPUT && modes[17] == GPIO_MODE_INPUT);
    CHECK(s.owners[0] == OPAL_PIN_I2C && s.owners[5] == OPAL_PIN_I2C);
    int old_writes = writes;
    CHECK(opal_tools_i2c_read(0x40, 0, &value) == ESP_ERR_INVALID_STATE);
    CHECK(writes == old_writes);
    levels[46] = 1;
    opal_tools_poll(false);
    CHECK(opal_tools_i2c_read(0x40, 0, &value) == ESP_ERR_INVALID_STATE);
    remove_error = ESP_OK;
    CHECK(opal_tools_release_all() == ESP_OK);
    opal_tools_get_status(&s);
    CHECK(!s.i2c_faulted && !s.i2c_sda && s.owners[0] == OPAL_PIN_FREE);

    /* Failure deleting the bus has the same ownership and pad guarantees. */
    CHECK(opal_tools_i2c_open(5, 8, 400000) == ESP_OK);
    delete_error = ESP_FAIL;
    levels[46] = 0;
    opal_tools_poll(true);
    CHECK(opal_tools_release_all() == ESP_FAIL);
    opal_tools_get_status(&s);
    CHECK(s.i2c_faulted && modes[18] == GPIO_MODE_INPUT && modes[15] == GPIO_MODE_INPUT);
    CHECK(opal_tools_release_all() == ESP_FAIL);
    CHECK(opal_tools_gpio_output(5, true) == ESP_ERR_INVALID_STATE);
    delete_error = ESP_OK;
    CHECK(opal_tools_release_all() == ESP_OK);
    CHECK(opal_tools_gpio_output(5, true) == ESP_OK);
    CHECK(opal_tools_gpio_output(6, true) == ESP_OK);
    CHECK(opal_tools_set_tf_in_use(true) == ESP_ERR_INVALID_STATE);
    CHECK(opal_tools_release(6) == ESP_OK);

    /* Scan progresses one address per poll, treats NACK as normal, and aborts
     * on a stuck bus/timeout rather than blocking for an entire scan. */
    levels[46] = 1;
    opal_tools_poll(false);
    CHECK(opal_tools_i2c_open(1, 2, 100000) == ESP_OK);
    CHECK(opal_tools_i2c_scan_start() == ESP_OK);
    probe_error = ESP_OK;
    int old_probes = probes;
    opal_tools_poll(false);
    opal_tools_get_status(&s);
    CHECK(probes == old_probes + 1 && s.scan_next == 9 && s.found_count == 1 && s.scanning);
    CHECK(s.found[1] == 1);
    probe_error = ESP_ERR_NOT_FOUND;
    opal_tools_poll(false);
    opal_tools_get_status(&s);
    CHECK(s.scan_next == 10 && s.found_count == 1 && s.scanning);
    probe_error = ESP_ERR_TIMEOUT;
    opal_tools_poll(false);
    opal_tools_get_status(&s);
    CHECK(!s.scanning && s.last_error == ESP_ERR_TIMEOUT);
    CHECK(opal_tools_gpio_output(1, false) == ESP_ERR_INVALID_STATE);
    CHECK(opal_tools_release(1) == ESP_OK);
    CHECK(opal_tools_gpio_output(1, false) == ESP_OK);
    CHECK(opal_tools_gpio_toggle(1) == ESP_OK && levels[42] == 1);
    CHECK(opal_tools_i2c_open(1, 2, 100000) == ESP_ERR_INVALID_STATE);

    /* Raw and debounced insertion never revoke an active PWM. An explicit
     * release still preserves ownership if detaching the pad fails. */
    CHECK(opal_tools_pwm(6, 2345, 100) == ESP_OK && stop_idle == 1);
    opal_tools_get_status(&s);
    CHECK(s.pwm_hz == 2344 && s.pwm_requested_hz == 2345);
    reset_fail_gpio = 17;
    levels[46] = 0;
    int old_stop_count = stop_count;
    CHECK(opal_tools_gpio_input(5) == ESP_OK);
    opal_tools_get_status(&s);
    CHECK(stop_count == old_stop_count && s.pwm_pin == 6 && s.owners[5] == OPAL_PIN_PWM);
    opal_tools_poll(true);
    CHECK(opal_tools_set_tf_in_use(true) == ESP_ERR_INVALID_STATE);
    CHECK(opal_tools_pwm_release() == ESP_FAIL);
    opal_tools_get_status(&s);
    CHECK(stop_count > old_stop_count && s.pwm_pin == 6 && s.owners[5] == OPAL_PIN_PWM);
    reset_fail_gpio = -1;
    CHECK(opal_tools_pwm_release() == ESP_OK);
    opal_tools_get_status(&s);
    CHECK(!s.pwm_pin && s.owners[5] == OPAL_PIN_FREE && s.owners[4] == OPAL_PIN_INPUT);

    const int stopped = stop_count;
    CHECK(opal_tools_pwm_release() == ESP_OK && stop_count == stopped);
    CHECK(opal_tools_set_tf_in_use(true) == ESP_OK);
    opal_tools_poll(false);
    CHECK(opal_tools_gpio_output(6, true) == ESP_ERR_INVALID_STATE);
    CHECK(opal_tools_i2c_open(1, 8, 100000) == ESP_ERR_INVALID_STATE);
    CHECK(opal_tools_gpio_input(5) == ESP_OK);
    opal_tools_get_status(&s);
    CHECK(s.tf_in_use && !s.card_present && !s.pwm_pin && s.owners[5] == OPAL_PIN_FREE);
    CHECK(s.owners[4] == OPAL_PIN_INPUT);
    CHECK(opal_tools_set_tf_in_use(false) == ESP_OK);
    CHECK(opal_tools_gpio_output(6, true) == ESP_OK);
    CHECK(opal_tools_release_all() == ESP_OK);

    CHECK(opal_tools_gpio_input(2) == ESP_OK);
    CHECK(opal_tools_uart_open(115200) == ESP_ERR_INVALID_STATE && !uart_installed);
    CHECK(opal_tools_release(2) == ESP_OK);
    CHECK(opal_tools_uart_open(76) == ESP_ERR_INVALID_ARG);
    CHECK(opal_tools_uart_open(5000001) == ESP_ERR_INVALID_ARG);
    CHECK(opal_tools_uart_open(1234) == ESP_OK);
    opal_uart_status_t baud_snapshot;
    CHECK(opal_tools_uart_snapshot(&baud_snapshot) && baud_snapshot.baud == 1235);
    CHECK(opal_tools_uart_close() == ESP_OK);
    CHECK(opal_tools_uart_open(77) == ESP_OK && opal_tools_uart_close() == ESP_OK);
    CHECK(opal_tools_uart_open(5000000) == ESP_OK && opal_tools_uart_close() == ESP_OK);
    uart_rate_error = ESP_FAIL;
    CHECK(opal_tools_uart_open(115200) == ESP_FAIL && !uart_installed);
    uart_rate_error = ESP_OK;
    CHECK(opal_tools_uart_open(115200) == ESP_OK);
    opal_tools_get_status(&s);
    CHECK(s.owners[0] == OPAL_PIN_UART && s.owners[1] == OPAL_PIN_UART);
    CHECK(opal_tools_i2c_open(1, 3, 100000) == ESP_ERR_INVALID_STATE);
    CHECK(opal_tools_gpio_output(1, true) == ESP_ERR_INVALID_STATE);
    CHECK(opal_tools_pwm(2, 1000, 50) == ESP_ERR_INVALID_STATE);
    CHECK(opal_tools_set_tf_in_use(true) == ESP_OK);
    uart_rx_count = 110;
    uart_event_type = UART_FIFO_OVF;
    const uint8_t payload[] = {0x00, 0x55, 0xff};
    CHECK(opal_tools_uart_send(payload, sizeof(payload)) == ESP_OK);
    CHECK(opal_tools_uart_send(payload, sizeof(payload)) == ESP_ERR_INVALID_STATE);
    uart_tx_allowance = 2;
    opal_tools_poll(false);
    opal_uart_status_t u;
    CHECK(opal_tools_uart_snapshot(&u) && u.open && u.rx_total == 110 && u.overruns == 1);
    CHECK(u.rx_length == 96 && u.rx[0] == 14 && u.rx[95] == 109);
    CHECK(u.pending_tx == 1 && u.tx_total == 2 && uart_out[0] == 0 && uart_out[1] == 0x55);
    CHECK(opal_tools_release(2) == ESP_OK && !uart_installed);
    opal_tools_poll(false);
    CHECK(opal_tools_uart_snapshot(&u) && !u.open && !u.pending_tx && u.tx_total == 2);
    CHECK(modes[42] == GPIO_MODE_INPUT && modes[41] == GPIO_MODE_INPUT && uart_out_size == 2);
    uart_pin_error = ESP_FAIL;
    CHECK(opal_tools_uart_open(115200) == ESP_FAIL);
    CHECK(modes[42] == GPIO_MODE_INPUT && modes[41] == GPIO_MODE_INPUT && !uart_installed);
    uart_pin_error = ESP_OK;
    CHECK(opal_tools_uart_open(115200) == ESP_OK);
    uart_delete_error = ESP_FAIL;
    CHECK(opal_tools_release_all() == ESP_FAIL);
    CHECK(opal_tools_uart_snapshot(&u) && !u.open && u.faulted);
    CHECK(modes[42] == GPIO_MODE_INPUT && modes[41] == GPIO_MODE_INPUT);
    CHECK(opal_tools_gpio_output(1, true) == ESP_ERR_INVALID_STATE);
    uart_delete_error = ESP_OK;
    CHECK(opal_tools_release_all() == ESP_OK && !uart_installed);
    CHECK(opal_tools_gpio_output(1, true) == ESP_OK);
    CHECK(opal_tools_release_all() == ESP_OK);
    return 0;
}
