// Custom TFT_eSPI setup for ESP32 with ILI9486 for Slave 1

#define ILI9486_DRIVER     // Define the display driver

// =======================
// === TFT PIN DEFINES ===
// =======================
#define TFT_MOSI 22        // Data out
#define TFT_SCLK 23        // Clock
#define TFT_CS   4         // Chip select
#define TFT_DC   21        // Data/Command
#define TFT_RST  5         // Reset pin (use -1 if tied to ESP32 reset)
#define TFT_MISO -1        // Not connected (no read)

// ======================
// === FONT LOAD OPTIONS ===
// ======================
#define LOAD_GLCD          // Font 1. Original 8-pixel font
#define LOAD_FONT2         // Small font
#define LOAD_FONT4         // Medium font
#define LOAD_FONT6         // Large font
#define LOAD_FONT7         // 7-segment font
#define LOAD_FONT8         // Big numbers font
#define LOAD_GFXFF         // FreeFonts
#define SMOOTH_FONT        // Anti-aliased fonts

// ======================
// === SPI FREQUENCIES ===
// ======================
#define SPI_FREQUENCY       10000000    // Lower to 10 MHz for stability
#define SPI_READ_FREQUENCY  10000000    // Match SPI frequency
#define SPI_TOUCH_FREQUENCY 2500000     // If using resistive touch IC (optional)
