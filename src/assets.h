// Custom images, stored raw in the "spiffs" data partition (no file system) and
// memory-mapped so drawing a full-screen background is just a memcpy.
//
// Layout (offsets inside the partition):
//   0x00000  header sector: magic, which icon / background slots hold an image
//   0x01000  16 icon slots, 1 KB apart: 20x20 RGB565, big-endian, 0xF81F = transparent
//   0x05000  background slots, 29 sectors apart: 240x240 RGB565, big-endian (sprite format)
#pragma once
#include <Arduino.h>
#include <esp_partition.h>
#include <esp_arduino_version.h>

namespace assets {

static const uint32_t MAGIC       = 0x4D544749;  // "MTGI"
static const int      ICON_PX     = 20;
static const uint32_t ICON_BYTES  = ICON_PX * ICON_PX * 2;   // 800
static const uint32_t ICON_SLOT   = 1024;
static const int      NUM_ICONS   = 16;
static const uint32_t ICON_OFF    = 0x1000;
static const uint32_t BG_BYTES    = 240 * 240 * 2;           // 115200
static const uint32_t BG_SLOT     = 29 * 4096;               // 118784, sector aligned
static const uint32_t BG_OFF      = ICON_OFF + NUM_ICONS * ICON_SLOT;  // 0x5000
static const int      MAX_BGS     = 12;
static const uint16_t TRANSPARENT = 0xF81F;

// Icon slots (shared with the flasher and the Wi-Fi page)
enum : uint8_t { IC_MONARCH, IC_INIT, IC_DAY, IC_NIGHT, IC_BLESS,
                 IC_ENERGY, IC_EXP, IC_TREASURE, IC_FOOD, IC_GOLD, IC_STORM, IC_RAD,
                 IC_POISON, IC_CMD };

struct Header { uint32_t magic; uint16_t ver; uint16_t iconMask; uint16_t bgMask; uint16_t pad; };

static const esp_partition_t* part = nullptr;
static const uint8_t* map = nullptr;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
static esp_partition_mmap_handle_t mapHandle;
#else
static spi_flash_mmap_handle_t mapHandle;
#endif
static Header hdr = {0, 0, 0, 0, 0};
static int numBgs = 0;

static void unmapAll() {
  if (map) { esp_partition_munmap(mapHandle); map = nullptr; }
}
static void mapAll() {
  unmapAll();
  const void* p = nullptr;
  if (part && esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, &p, &mapHandle) == ESP_OK)
    map = (const uint8_t*)p;
}

static void begin() {
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (!part) return;
  numBgs = (int)((part->size > BG_OFF ? part->size - BG_OFF : 0) / BG_SLOT);
  if (numBgs > MAX_BGS) numBgs = MAX_BGS;
  Header h;
  if (esp_partition_read(part, 0, &h, sizeof(h)) == ESP_OK && h.magic == MAGIC) hdr = h;
  else hdr = {MAGIC, 1, 0, 0, 0};   // fresh / foreign data: treat as empty
  mapAll();
}

static bool ok() { return part != nullptr; }

static bool writeHeader() {
  if (esp_partition_erase_range(part, 0, 4096) != ESP_OK) return false;
  return esp_partition_write(part, 0, &hdr, sizeof(hdr)) == ESP_OK;
}

static const uint8_t* icon(int slot) {
  if (!map || slot < 0 || slot >= NUM_ICONS || !(hdr.iconMask & (1u << slot))) return nullptr;
  return map + ICON_OFF + slot * ICON_SLOT;
}
static const uint8_t* bg(int slot) {
  if (!map || slot < 0 || slot >= numBgs || !(hdr.bgMask & (1u << slot))) return nullptr;
  return map + BG_OFF + slot * BG_SLOT;
}

// Icons share 4 KB sectors, so writing one is read-modify-write of its sector.
static bool putIcon(int slot, const uint8_t* data) {
  if (!part || slot < 0 || slot >= NUM_ICONS) return false;
  uint32_t off = ICON_OFF + slot * ICON_SLOT, sec = off & ~0xFFFu;
  uint8_t* buf = (uint8_t*)malloc(4096);
  if (!buf) return false;
  bool good = esp_partition_read(part, sec, buf, 4096) == ESP_OK;
  memcpy(buf + (off - sec), data, ICON_BYTES);
  unmapAll();
  good = good && esp_partition_erase_range(part, sec, 4096) == ESP_OK
              && esp_partition_write(part, sec, buf, 4096) == ESP_OK;
  free(buf);
  if (good) { hdr.iconMask |= (1u << slot); good = writeHeader(); }
  mapAll();
  return good;
}

// Backgrounds stream in: beginBg erases the slot, writeBg appends, endBg marks it present.
static bool beginBg(int slot) {
  if (!part || slot < 0 || slot >= numBgs) return false;
  unmapAll();
  hdr.bgMask &= ~(1u << slot);
  bool good = writeHeader() && esp_partition_erase_range(part, BG_OFF + slot * BG_SLOT, BG_SLOT) == ESP_OK;
  if (!good) mapAll();
  return good;
}
static bool writeBg(int slot, uint32_t at, const uint8_t* data, uint32_t n) {
  if (at + n > BG_BYTES) return false;
  return esp_partition_write(part, BG_OFF + slot * BG_SLOT + at, data, n) == ESP_OK;
}
static bool endBg(int slot, bool complete) {
  if (complete) hdr.bgMask |= (1u << slot);
  bool good = writeHeader();
  mapAll();
  return good && complete;
}

static bool remove(bool isBg, int slot) {
  if (!part) return false;
  if (isBg) { if (slot < 0 || slot >= numBgs) return false; hdr.bgMask &= ~(1u << slot); }
  else      { if (slot < 0 || slot >= NUM_ICONS) return false; hdr.iconMask &= ~(1u << slot); }
  unmapAll();
  bool good = writeHeader();
  mapAll();
  return good;
}

}  // namespace assets
