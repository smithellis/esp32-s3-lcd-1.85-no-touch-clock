// Panel bring-up follows Waveshare's reference code for this board
// (github.com/waveshareteam/ESP32-S3-LCD-1.85): same pins, same ID probe and
// the same vendor init tables, so it behaves like the factory firmware.
#include "lcd.h"

#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_lcd_st77916.h"

#define PIN_SCK 40
#define PIN_D0 46
#define PIN_D1 45
#define PIN_D2 42
#define PIN_D3 41
#define PIN_CS 21
#define LCD_HOST SPI2_HOST
#define LCD_CLK_HZ (80 * 1000 * 1000)
#define BAND_BYTES (LCD_W * LCD_BAND_ROWS * 2)

static const char *TAG = "lcd";

// Init sequence for the newer panel revision (ID 00 02 7F 7F).
#include "st77916_init_new.inc"

static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_idle, s_lock;
static uint16_t *s_band[LCD_BAND_BUFFERS];

static bool on_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata, void *ctx) {
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(s_idle, &woken);
  return woken == pdTRUE;
}

bool lcd_begin(void) {
  s_idle = xSemaphoreCreateBinary();
  xSemaphoreGive(s_idle);
  s_lock = xSemaphoreCreateMutex();
  for (int i = 0; i < LCD_BAND_BUFFERS; i++) {
    s_band[i] = heap_caps_malloc(BAND_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_band[i]) return false;
  }

  const spi_bus_config_t bus = {
      .sclk_io_num = PIN_SCK,
      .data0_io_num = PIN_D0,
      .data1_io_num = PIN_D1,
      .data2_io_num = PIN_D2,
      .data3_io_num = PIN_D3,
      .max_transfer_sz = BAND_BYTES + 16,
      .flags = SPICOMMON_BUSFLAG_MASTER,
  };
  if (spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
    ESP_LOGE(TAG, "spi bus init failed");
    return false;
  }

  esp_lcd_panel_io_spi_config_t io_cfg = {
      .cs_gpio_num = PIN_CS,
      .dc_gpio_num = -1,
      .spi_mode = 0,
      .pclk_hz = 3 * 1000 * 1000,  // slow for the ID read
      .trans_queue_depth = 4,
      .lcd_cmd_bits = 32,
      .lcd_param_bits = 8,
      .flags = {.quad_mode = 1},
  };
  esp_lcd_panel_io_handle_t io = NULL;
  if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io) != ESP_OK) return false;

  // Two panel revisions exist; the ID register says which init table to use.
  uint8_t id[4] = {0};
  esp_err_t err = esp_lcd_panel_io_rx_param(io, (0x0B << 24) | (0x04 << 8), id, sizeof id);
  ESP_LOGI(TAG, "panel id: %02x %02x %02x %02x (read %s)", id[0], id[1], id[2], id[3], err == ESP_OK ? "ok" : "failed");
  printf("[lcd] panel id %02x %02x %02x %02x\n", id[0], id[1], id[2], id[3]);
  esp_lcd_panel_io_del(io);

  io_cfg.pclk_hz = LCD_CLK_HZ;
  io_cfg.on_color_trans_done = on_color_done;
  if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io) != ESP_OK) return false;

  st77916_vendor_config_t vendor = {.flags = {.use_qspi_interface = 1}};
  if (id[0] == 0x00 && id[1] == 0x02 && id[2] == 0x7F && id[3] == 0x7F) {
    vendor.init_cmds = vendor_specific_init_new;
    vendor.init_cmds_size = sizeof(vendor_specific_init_new) / sizeof(vendor_specific_init_new[0]);
    printf("[lcd] using init table for panel revision 2\n");
  } else {
    printf("[lcd] using default init table\n");
  }
  const esp_lcd_panel_dev_config_t panel_cfg = {
      .reset_gpio_num = -1,  // reset is on the I2C expander, pulsed by the caller
      .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
      .bits_per_pixel = 16,
      .vendor_config = &vendor,
  };
  if (esp_lcd_new_panel_st77916(io, &panel_cfg, &s_panel) != ESP_OK) return false;
  if (esp_lcd_panel_reset(s_panel) != ESP_OK) return false;
  if (esp_lcd_panel_init(s_panel) != ESP_OK) return false;
  if (esp_lcd_panel_disp_on_off(s_panel, true) != ESP_OK) return false;
  return true;
}

uint16_t *lcd_band_buffer(int i) { return s_band[i % LCD_BAND_BUFFERS]; }

void lcd_push_rect(int x, int y, int w, int h, const uint16_t *pixels) {
  xSemaphoreTake(s_lock, portMAX_DELAY);  // one task talks to the panel at a time
  xSemaphoreTake(s_idle, pdMS_TO_TICKS(500));
  esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, pixels);
  xSemaphoreGive(s_lock);
}

void lcd_flush(void) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  xSemaphoreTake(s_idle, pdMS_TO_TICKS(500));
  xSemaphoreGive(s_idle);
  xSemaphoreGive(s_lock);
}
