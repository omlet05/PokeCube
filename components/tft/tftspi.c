/*
 *  Module supporting SPI TFT displays based on ILI9341, ILI9488, ST7789V
 *  and ST7735 controllers.
 *
 *  Ported to the standard ESP-IDF spi_master driver (ESP-IDF v5.x,
 *  ESP32-S3 compatible). The original LoBo "direct transfer mode" code
 *  poked SPI hardware registers directly and does not work on ESP32-S3;
 *  all transfers here go through spi_device_transmit() with DMA-capable
 *  buffers.
 *
*/

#include <string.h>
#include "tftspi.h"
#include "esp_system.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "esp_rom_gpio.h"


// ====================================================
// ==== Global variables, default values ==============

// Converts colors to grayscale if set to 1
uint8_t gray_scale = 0;
// Spi clock for reading data from display memory in Hz
uint32_t max_rdclock = 8000000;

// Default display dimensions
int _width = DEFAULT_TFT_DISPLAY_WIDTH;
int _height = DEFAULT_TFT_DISPLAY_HEIGHT;

// Display type, DISP_TYPE_ILI9488 or DISP_TYPE_ILI9341
uint8_t tft_disp_type = DEFAULT_DISP_TYPE;

// Spi device handles for display and touch screen
spi_device_handle_t disp_spi = NULL;
spi_device_handle_t ts_spi = NULL;

// ====================================================


static color_t *trans_cline = NULL;

// DMA-capable scratch buffer used to chunk bulk transfers
// (spi_master with DMA requires DMA-capable buffers)
#define TFT_DMA_CHUNK_BYTES 4080   // must be multiple of 3 (color_t = 3 bytes)
static uint8_t *dma_buf = NULL;

// RGB to GRAYSCALE constants
// 0.2989  0.5870  0.1140
#define GS_FACT_R 0.2989
#define GS_FACT_G 0.4870
#define GS_FACT_B 0.2140



// ==== Functions =====================

static uint8_t *get_dma_buf(void)
{
	if (dma_buf == NULL) {
		dma_buf = heap_caps_malloc(TFT_DMA_CHUNK_BYTES, MALLOC_CAP_DMA);
	}
	return dma_buf;
}

//------------------------------------------------------
// All transfers are synchronous (spi_device_transmit blocks),
// so there is nothing to wait for; only free the line buffer.
esp_err_t wait_trans_finish(uint8_t free_line)
{
	if ((free_line) && (trans_cline)) {
		free(trans_cline);
		trans_cline = NULL;
	}
	return ESP_OK;
}

//-------------------------------
esp_err_t disp_select()
{
	wait_trans_finish(1);
	gpio_set_level(PIN_NUM_CS, 0);
	return ESP_OK;
}

//---------------------------------
esp_err_t disp_deselect()
{
	wait_trans_finish(1);
	gpio_set_level(PIN_NUM_CS, 1);
	return ESP_OK;
}

// Transmit 'len' bytes to the display (chunked through the DMA buffer)
//-----------------------------------------------------------------------
static esp_err_t _spi_tx(const uint8_t *data, size_t len)
{
	if (len == 0) return ESP_OK;

	spi_transaction_t t;
	if (len <= 4) {
		// short transfers: use the in-transaction buffer (no DMA needed)
		memset(&t, 0, sizeof(t));
		memcpy(t.tx_data, data, len);
		t.length = len * 8;
		t.flags = SPI_TRANS_USE_TXDATA;
		return spi_device_transmit(disp_spi, &t);
	}

	uint8_t *buf = get_dma_buf();
	if (buf == NULL) return ESP_ERR_NO_MEM;

	while (len > 0) {
		size_t n = (len > TFT_DMA_CHUNK_BYTES) ? TFT_DMA_CHUNK_BYTES : len;
		memcpy(buf, data, n);
		memset(&t, 0, sizeof(t));
		t.length = n * 8;
		t.tx_buffer = buf;
		esp_err_t ret = spi_device_transmit(disp_spi, &t);
		if (ret != ESP_OK) return ret;
		data += n;
		len -= n;
	}
	return ESP_OK;
}

// Send 1 byte display command, display must be selected
//------------------------------------------------
void disp_spi_transfer_cmd(int8_t cmd) {
	uint8_t c = (uint8_t)cmd;
    // Set DC to 0 (command mode);
    gpio_set_level(PIN_NUM_DC, 0);
    _spi_tx(&c, 1);
}

// Send command with data to display, display must be selected
//----------------------------------------------------------------------------------
void disp_spi_transfer_cmd_data(int8_t cmd, uint8_t *data, uint32_t len) {
	uint8_t c = (uint8_t)cmd;
    gpio_set_level(PIN_NUM_DC, 0);
    _spi_tx(&c, 1);

	if ((len == 0) || (data == NULL)) return;

    // Set DC to 1 (data mode);
	gpio_set_level(PIN_NUM_DC, 1);
	_spi_tx(data, len);
}

// Set the address window for display write & read commands, display must be selected
//---------------------------------------------------------------------------------------------------
static void disp_spi_transfer_addrwin(uint16_t x1, uint16_t x2, uint16_t y1, uint16_t y2) {
	uint8_t wd[4];

    gpio_set_level(PIN_NUM_DC, 0);
    wd[0] = (uint8_t)TFT_CASET;
    _spi_tx(wd, 1);

    gpio_set_level(PIN_NUM_DC, 1);
    wd[0] = (uint8_t)(x1 >> 8);
    wd[1] = (uint8_t)(x1 & 0xff);
    wd[2] = (uint8_t)(x2 >> 8);
    wd[3] = (uint8_t)(x2 & 0xff);
    _spi_tx(wd, 4);

    gpio_set_level(PIN_NUM_DC, 0);
    wd[0] = (uint8_t)TFT_PASET;
    _spi_tx(wd, 1);

    gpio_set_level(PIN_NUM_DC, 1);
    wd[0] = (uint8_t)(y1 >> 8);
    wd[1] = (uint8_t)(y1 & 0xff);
    wd[2] = (uint8_t)(y2 >> 8);
    wd[3] = (uint8_t)(y2 & 0xff);
    _spi_tx(wd, 4);
}

// Convert color to gray scale
//----------------------------------------------
static color_t color2gs(color_t color)
{
	color_t _color;
    float gs_clr = GS_FACT_R * color.r + GS_FACT_G * color.g + GS_FACT_B * color.b;
    if (gs_clr > 255) gs_clr = 255;

    _color.r = (uint8_t)gs_clr;
    _color.g = (uint8_t)gs_clr;
    _color.b = (uint8_t)gs_clr;

    return _color;
}

// Set display pixel at given coordinates to given color
//------------------------------------------------------------------------
void drawPixel(int16_t x, int16_t y, color_t color, uint8_t sel)
{
	if (sel) {
		if (disp_select()) return;
	}
	else wait_trans_finish(1);

    color_t _color = color;
	if (gray_scale) _color = color2gs(color);

	disp_spi_transfer_addrwin(x, x+1, y, y+1);

	// Send RAM WRITE command
    uint8_t c = (uint8_t)TFT_RAMWR;
    gpio_set_level(PIN_NUM_DC, 0);
    _spi_tx(&c, 1);

    // Set DC to 1 (data mode) and send the 3 color bytes
	gpio_set_level(PIN_NUM_DC, 1);
	uint8_t px[3] = { _color.r, _color.g, _color.b };
	_spi_tx(px, 3);

   if (sel) disp_deselect();
}

// ================================================================
// === Main function to send data to display ======================
// If  rep==true:  repeat sending color data to display 'len' times
// If rep==false:  send 'len' color data from color buffer to display
// ** Device must already be selected and address window set **
// ================================================================
//----------------------------------------------------------------------------------------------
static void _TFT_pushColorRep(color_t *color, uint32_t len, uint8_t rep, uint8_t wait)
{
	if (len == 0) return;

	// Send RAM WRITE command
    uint8_t c = (uint8_t)TFT_RAMWR;
    gpio_set_level(PIN_NUM_DC, 0);
    _spi_tx(&c, 1);

	gpio_set_level(PIN_NUM_DC, 1);								// Set DC to 1 (data mode);

	uint8_t *buf = get_dma_buf();
	if (buf == NULL) return;

	if (rep) {
		// ==== Repeat color ====
		color_t _color = color[0];
		if (gray_scale) _color = color2gs(_color);

		uint32_t chunk_colors = TFT_DMA_CHUNK_BYTES / 3;
		uint32_t to_send = len;
		while (to_send > 0) {
			uint32_t n = (to_send > chunk_colors) ? chunk_colors : to_send;
			for (uint32_t i = 0; i < n; i++) {
				((color_t *)buf)[i] = _color;
			}
			_spi_tx(buf, n * 3);
			to_send -= n;
		}
	}
	else {
		// ==== Send 'len' colors from buffer ====
		uint32_t chunk_colors = TFT_DMA_CHUNK_BYTES / 3;
		uint32_t sent = 0;
		while (sent < len) {
			uint32_t n = (len - sent > chunk_colors) ? chunk_colors : (len - sent);
			for (uint32_t i = 0; i < n; i++) {
				color_t _color = color[sent + i];
				if (gray_scale) _color = color2gs(_color);
				((color_t *)buf)[i] = _color;
			}
			_spi_tx(buf, n * 3);
			sent += n;
		}
	}

	if (wait) wait_trans_finish(1);
}

// Write 'len' color data to TFT 'window' (x1,y2),(x2,y2)
//-------------------------------------------------------------------------------------------
void TFT_pushColorRep(int x1, int y1, int x2, int y2, color_t color, uint32_t len)
{
	if (disp_select() != ESP_OK) return;

	// ** Send address window **
	disp_spi_transfer_addrwin(x1, x2, y1, y2);

	_TFT_pushColorRep(&color, len, 1, 1);

	disp_deselect();
}

// Write 'len' color data to TFT 'window' (x1,y2),(x2,y2) from given buffer
// ** Device must already be selected **
//-----------------------------------------------------------------------------------
void send_data(int x1, int y1, int x2, int y2, uint32_t len, color_t *buf)
{
	// ** Send address window **
	disp_spi_transfer_addrwin(x1, x2, y1, y2);
	_TFT_pushColorRep(buf, len, 0, 0);
}

// Reads 'len' pixels/colors from the TFT's GRAM 'window'
// 'buf' is an array of bytes with 1st byte reserved for reading 1 dummy byte
// and the rest is actually an array of color_t values
//--------------------------------------------------------------------------------------------
int read_data(int x1, int y1, int x2, int y2, int len, uint8_t *buf, uint8_t set_sp)
{
#if PIN_NUM_MISO < 0
	(void)x1; (void)y1; (void)x2; (void)y2; (void)len; (void)buf; (void)set_sp;
	return -1; // no MISO pin on this board
#else
	uint8_t *dbuf = get_dma_buf();
	if (dbuf == NULL) return -1;

	memset(buf, 0, len*sizeof(color_t));

	if (disp_select() != ESP_OK) return -2;

	// ** Send address window **
	disp_spi_transfer_addrwin(x1, x2, y1, y2);

    // ** GET pixels/colors **
	disp_spi_transfer_cmd(TFT_RAMRD);

	// Set DC to 1 (data mode); read 1 dummy byte + len*3 color bytes
	gpio_set_level(PIN_NUM_DC, 1);

	size_t total = len * 3 + 1;
	size_t done = 0;
	while (done < total) {
		size_t n = (total - done > TFT_DMA_CHUNK_BYTES) ? TFT_DMA_CHUNK_BYTES : (total - done);
		spi_transaction_t t;
		memset(&t, 0, sizeof(t));
		t.length = 0;
		t.rxlength = n * 8;
		t.rx_buffer = dbuf;
		esp_err_t res = spi_device_transmit(disp_spi, &t);
		if (res != ESP_OK) { disp_deselect(); return res; }
		memcpy(buf + done, dbuf, n);
		done += n;
	}

	disp_deselect();
    return ESP_OK;
#endif
}

// Reads one pixel/color from the TFT's GRAM at position (x,y)
//-----------------------------------------------
color_t readPixel(int16_t x, int16_t y)
{
    uint8_t color_buf[sizeof(color_t)+1] = {0};

    read_data(x, y, x+1, y+1, 1, color_buf, 1);

    color_t color;
	color.r = color_buf[1];
	color.g = color_buf[2];
	color.b = color_buf[3];
	return color;
}

#if USE_TOUCH != TOUCH_TYPE_NONE
// get 16-bit data from touch controller for specified type
// ** Touch device must already be selected **
//----------------------------------------
int touch_get_data(uint8_t type)
{
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    uint8_t txdata = type;
    uint8_t rxdata[2] = {0};

    t.length = 8;
    t.tx_buffer = &txdata;
    t.rxlength = 16;
    t.rx_buffer = &rxdata;

    if (spi_device_transmit(ts_spi, &t) != ESP_OK) return -1;
    return (((int)(rxdata[0] << 8) | (int)(rxdata[1])) >> 4);
}
#endif

// Find maximum spi clock for successful read from display RAM
// ** Must be used AFTER the display is initialized **
//======================
uint32_t find_rd_speed()
{
	// Reading display RAM is not supported on boards without MISO;
	// just return the default read clock.
	return max_rdclock;
}

//---------------------------------------------------------------------------
// Companion code to the initialization table.
// Reads and issues a series of LCD commands stored in byte array
//---------------------------------------------------------------------------
static void commandList(spi_device_handle_t spi, const uint8_t *addr) {
  (void)spi;
  uint8_t  numCommands, numArgs, cmd;
  uint16_t ms;

  numCommands = *addr++;				// Number of commands to follow
  while(numCommands--) {				// For each command...
    cmd = *addr++;						// save command
    numArgs  = *addr++;					// Number of args to follow
    ms       = numArgs & TFT_CMD_DELAY;	// If high bit set, delay follows args
    numArgs &= ~TFT_CMD_DELAY;			// Mask out delay bit

	disp_spi_transfer_cmd_data(cmd, (uint8_t *)addr, numArgs);

	addr += numArgs;

    if(ms) {
      ms = *addr++;              // Read post-command delay time (ms)
      if(ms == 255) ms = 500;    // If 255, delay for 500 ms
	  vTaskDelay(ms / portTICK_PERIOD_MS);
    }
  }
}

//==================================
void _tft_setRotation(uint8_t rot) {
	uint8_t rotation = rot & 3; // can't be higher than 3
	uint8_t send = 1;
	uint8_t madctl = 0;
	uint16_t tmp;

    if ((rotation & 1)) {
        // in landscape modes must be width > height
        if (_width < _height) {
            tmp = _width;
            _width  = _height;
            _height = tmp;
        }
    }
    else {
        // in portrait modes must be width < height
        if (_width > _height) {
            tmp = _width;
            _width  = _height;
            _height = tmp;
        }
    }
    #if TFT_INVERT_ROTATION
    switch (rotation) {
        case PORTRAIT:
        madctl = (MADCTL_MV | TFT_RGB_BGR);
        break;
        case LANDSCAPE:
        madctl = (MADCTL_MX | TFT_RGB_BGR);
        break;
        case PORTRAIT_FLIP:
        madctl = (MADCTL_MV | TFT_RGB_BGR);
        break;
        case LANDSCAPE_FLIP:
        madctl = (MADCTL_MY | TFT_RGB_BGR);
        break;
    }
    #elif TFT_INVERT_ROTATION1
    switch (rotation) {
        case PORTRAIT:
        madctl = (MADCTL_MY | MADCTL_MX | TFT_RGB_BGR);
        break;
        case LANDSCAPE:
        madctl = (MADCTL_MY | MADCTL_MV | TFT_RGB_BGR);
        break;
        case PORTRAIT_FLIP:
        madctl = (TFT_RGB_BGR);
        break;
        case LANDSCAPE_FLIP:
        madctl = (MADCTL_MX | MADCTL_MV | TFT_RGB_BGR);
        break;
    }
    #elif TFT_INVERT_ROTATION2
    switch (rotation) {
        case PORTRAIT:
        madctl = (MADCTL_MX | MADCTL_MV | TFT_RGB_BGR);
        break;
        case LANDSCAPE:
        madctl = (TFT_RGB_BGR);
        break;
        case PORTRAIT_FLIP:
        madctl = (MADCTL_MY | MADCTL_MV | TFT_RGB_BGR);
        break;
        case LANDSCAPE_FLIP:
        madctl = (MADCTL_MY | MADCTL_MX | TFT_RGB_BGR);
        break;
    }
    #else
    switch (rotation) {
        case PORTRAIT:
        madctl = (MADCTL_MX | TFT_RGB_BGR);
        break;
        case LANDSCAPE:
        madctl = (MADCTL_MV | TFT_RGB_BGR);
        break;
        case PORTRAIT_FLIP:
        madctl = (MADCTL_MY | TFT_RGB_BGR);
        break;
        case LANDSCAPE_FLIP:
        madctl = (MADCTL_MX | MADCTL_MY | MADCTL_MV | TFT_RGB_BGR);
        break;
    }
    #endif
	if (send) {
		if (disp_select() == ESP_OK) {
			disp_spi_transfer_cmd_data(TFT_MADCTL, &madctl, 1);
			disp_deselect();
		}
	}

}

//=================
void TFT_PinsInit()
{
    // Route all used pins to GPIO control
    esp_rom_gpio_pad_select_gpio(PIN_NUM_CS);
    esp_rom_gpio_pad_select_gpio(PIN_NUM_MOSI);
    esp_rom_gpio_pad_select_gpio(PIN_NUM_CLK);
    esp_rom_gpio_pad_select_gpio(PIN_NUM_DC);
#if PIN_NUM_MISO >= 0
    esp_rom_gpio_pad_select_gpio(PIN_NUM_MISO);
    gpio_set_direction(PIN_NUM_MISO, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_NUM_MISO, GPIO_PULLUP_ONLY);
#endif
    gpio_set_direction(PIN_NUM_CS, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_NUM_MOSI, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_NUM_CLK, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_NUM_DC, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_NUM_CS, 1);
    gpio_set_level(PIN_NUM_DC, 0);
#if USE_TOUCH
    esp_rom_gpio_pad_select_gpio(PIN_NUM_TCS);
    gpio_set_direction(PIN_NUM_TCS, GPIO_MODE_OUTPUT);
#endif
#if PIN_NUM_BCKL > 0 && !BACKLIGHT_USE_PWM
    esp_rom_gpio_pad_select_gpio(PIN_NUM_BCKL);
    gpio_set_direction(PIN_NUM_BCKL, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_NUM_BCKL, PIN_BCKL_OFF);
#endif

#if PIN_NUM_RST
    esp_rom_gpio_pad_select_gpio(PIN_NUM_RST);
    gpio_set_direction(PIN_NUM_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_NUM_RST, 0);
#endif
}

// Initialize the display
// ====================
void TFT_display_init()
{
    esp_err_t ret;

#if PIN_NUM_RST
    //Reset the display
    gpio_set_level(PIN_NUM_RST, 0);
    vTaskDelay(20 / portTICK_PERIOD_MS);
    gpio_set_level(PIN_NUM_RST, 1);
    vTaskDelay(150 / portTICK_PERIOD_MS);
#endif

    ret = disp_select();
    assert(ret==ESP_OK);
    //Send all the initialization commands
	if (tft_disp_type == DISP_TYPE_ILI9341) {
		commandList(disp_spi, ILI9341_init);
	}
	else if (tft_disp_type == DISP_TYPE_ILI9488) {
		commandList(disp_spi, ILI9488_init);
	}
	else if (tft_disp_type == DISP_TYPE_ST7789V) {
		commandList(disp_spi, ST7789V_init);
	}
	else if (tft_disp_type == DISP_TYPE_ST7735) {
		commandList(disp_spi, STP7735_init);
	}
	else if (tft_disp_type == DISP_TYPE_ST7735R) {
		commandList(disp_spi, STP7735R_init);
		commandList(disp_spi, Rcmd2green);
		commandList(disp_spi, Rcmd3);
	}
	else if (tft_disp_type == DISP_TYPE_ST7735B) {
		commandList(disp_spi, STP7735R_init);
		commandList(disp_spi, Rcmd2red);
		commandList(disp_spi, Rcmd3);
	    uint8_t dt = 0xC0;
		disp_spi_transfer_cmd_data(TFT_MADCTL, &dt, 1);
	}
	else assert(0);

    ret = disp_deselect();
	assert(ret==ESP_OK);

	// Clear screen
    _tft_setRotation(PORTRAIT);
	TFT_pushColorRep(TFT_STATIC_WIDTH_OFFSET, TFT_STATIC_HEIGHT_OFFSET, _width + TFT_STATIC_WIDTH_OFFSET -1, _height + TFT_STATIC_HEIGHT_OFFSET -1, (color_t){0,0,0}, (uint32_t)(_height*_width));

	///Enable backlight
#if PIN_NUM_BCKL > 0 && !BACKLIGHT_USE_PWM
    gpio_set_level(PIN_NUM_BCKL, PIN_BCKL_ON);
#endif
}
