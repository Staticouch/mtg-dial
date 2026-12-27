// Custom images, stored raw in the "spiffs" data partition (no file system) and
// memory-mapped so drawing a full-screen background is just a memcpy.
//
// Layout (offsets inside the partition):
//   0x00000  header sector: magic, which icon / background slots hold an image
//   0x01000  16 icon slots, 1 KB apart: 20x20 RGB565, big-endian, 0xF81F = transparent
//   0x05000  background slots, 29 sectors apart: 240x240 RGB565, big-endian (sprite format)
//   after 12 background slots: 16 more icon slots (16-31), same format as the first 16
//   0x165000 the user's fonts (packs from flasher/fontpack.py): one slot, or three on the knob
//   0x200000 startup animation (only if the partition reaches past it: Waveshare knob)
//            built by the flasher: AnimHdr, frame offset table, then one JPEG per frame
#pragma once
#include <Arduino.h>
#include <esp_partition.h>
#include <esp_arduino_version.h>

namespace assets {

static const uint32_t MAGIC       = 0x4D544749;  // "MTGI"
static const int      ICON_PX     = 20;
static const uint32_t ICON_BYTES  = ICON_PX * ICON_PX * 2;   // 800
static const uint32_t ICON_SLOT   = 1024;
static const int      ICONS_LO    = 16;     // slots 0-15 (first area)
static const int      NUM_ICONS   = 32;     // slots 16-31 live after the backgrounds
static const uint32_t ICON_OFF    = 0x1000;
static const uint32_t BG_BYTES    = 240 * 240 * 2;           // 115200
static const uint32_t BG_SLOT     = 29 * 4096;               // 118784, sector aligned
static const uint32_t BG_OFF      = ICON_OFF + ICONS_LO * ICON_SLOT;   // 0x5000
static const int      MAX_BGS     = 12;
static const uint32_t ICON2_OFF   = BG_OFF + MAX_BGS * BG_SLOT;          // 0x161000
static const uint16_t TRANSPARENT = 0xF81F;

// Fixed icon slots. Counter icons come from the counter table in main.cpp (CtrDef::icon);
// the flasher asks the Dial for the full list (USB command ICONLIST).
enum : uint8_t { IC_MONARCH = 0, IC_INIT = 1, IC_DAY = 2, IC_NIGHT = 3, IC_BLESS = 4,
                 IC_POISON = 12, IC_CMD = 13 };

// iconHi was padding (always 0) in older headers, so old storage reads fine.
struct Header { uint32_t magic; uint16_t ver; uint16_t iconMask; uint16_t bgMask; uint16_t iconHi; };

static const esp_partition_t* part = nullptr;
static const uint8_t* map = nullptr;
static uint32_t mapGen = 0;    // goes up whenever stored images may have moved or changed
#if ESP_ARDUINO_VERSION_MAJOR >= 3
static esp_partition_mmap_handle_t mapHandle;
#else
static spi_flash_mmap_handle_t mapHandle;
#endif
static Header hdr = {0, 0, 0, 0, 0};
static int numBgs = 0;
static bool hiIcons = false;   // partition big enough for slots 16-31

static uint32_t iconMaskAll() { return (uint32_t)hdr.iconMask | ((uint32_t)hdr.iconHi << 16); }
static void setIconBit(int slot, bool on) {
  uint16_t& m = slot < ICONS_LO ? hdr.iconMask : hdr.iconHi;
  uint16_t bit = (uint16_t)(1u << (slot % ICONS_LO));
  if (on) m |= bit; else m &= ~bit;
}
static bool iconSlotOk(int slot) { return slot >= 0 && (slot < ICONS_LO || (hiIcons && slot < NUM_ICONS)); }
static uint32_t iconOff(int slot) {
  return slot < ICONS_LO ? ICON_OFF + slot * ICON_SLOT : ICON2_OFF + (slot - ICONS_LO) * ICON_SLOT;
}

static void unmapAll() {
  if (map) { esp_partition_munmap(mapHandle); map = nullptr; }
}
static void mapAll() {
  unmapAll();
  const void* p = nullptr;
  mapGen++;
  if (part && esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, &p, &mapHandle) == ESP_OK)
    map = (const uint8_t*)p;
}

static void begin() {
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (!part) return;
  numBgs = (int)((part->size > BG_OFF ? part->size - BG_OFF : 0) / BG_SLOT);
  if (numBgs > MAX_BGS) numBgs = MAX_BGS;
  hiIcons = numBgs == MAX_BGS && part->size >= ICON2_OFF + (NUM_ICONS - ICONS_LO) * ICON_SLOT;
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
  if (!map || !iconSlotOk(slot) || !(iconMaskAll() & (1UL << slot))) return nullptr;
  return map + iconOff(slot);
}
static const uint8_t* bg(int slot) {
  if (!map || slot < 0 || slot >= numBgs || !(hdr.bgMask & (1u << slot))) return nullptr;
  return map + BG_OFF + slot * BG_SLOT;
}

// Icons share 4 KB sectors, so writing one is read-modify-write of its sector.
static bool putIcon(int slot, const uint8_t* data) {
  if (!part || !iconSlotOk(slot)) return false;
  uint32_t off = iconOff(slot), sec = off & ~0xFFFu;
  uint8_t* buf = (uint8_t*)malloc(4096);
  if (!buf) return false;
  bool good = esp_partition_read(part, sec, buf, 4096) == ESP_OK;
  memcpy(buf + (off - sec), data, ICON_BYTES);
  unmapAll();
  good = good && esp_partition_erase_range(part, sec, 4096) == ESP_OK
              && esp_partition_write(part, sec, buf, 4096) == ESP_OK;
  free(buf);
  if (good) { setIconBit(slot, true); good = writeHeader(); }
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
  else      { if (!iconSlotOk(slot)) return false; setIconBit(slot, false); }
  unmapAll();
  bool good = writeHeader();
  mapAll();
  return good;
}

// ---------------------------------------------------------------- startup animation
static const uint32_t ANIM_MAGIC = 0x4147544D;   // "MTGA"
static const uint32_t ANIM_OFF   = 0x200000;
struct AnimHdr {
  uint32_t magic;
  uint16_t ver, frames, frameMs, holdMs, w, h;
  uint32_t dataLen;           // whole blob, header included
};                            // followed by uint32_t offset[frames + 1] (from blob start)

static uint32_t animMax() {
  return part && part->size > ANIM_OFF + 0x10000 ? part->size - ANIM_OFF : 0;
}

// The stored animation if it's complete and sane, else nullptr.
static const AnimHdr* anim() {
  uint32_t max = animMax();
  if (!map || !max) return nullptr;
  const AnimHdr* h = (const AnimHdr*)(map + ANIM_OFF);
  if (h->magic != ANIM_MAGIC || h->ver != 1 || !h->frames || h->frames > 2000) return nullptr;
  if (h->dataLen > max || sizeof(AnimHdr) + 4u * (h->frames + 1) > h->dataLen) return nullptr;
  const uint32_t* off = (const uint32_t*)(h + 1);
  for (int i = 0; i < h->frames; i++)
    if (off[i] >= off[i + 1] || off[i + 1] > h->dataLen) return nullptr;
  return h;
}
static const uint8_t* animFrame(const AnimHdr* h, int i, uint32_t& len) {
  const uint32_t* off = (const uint32_t*)(h + 1);
  len = off[i + 1] - off[i];
  return (const uint8_t*)h + off[i];
}

// Animations and fonts stream in like a background; sectors are erased as the data reaches them.
// The first 4 bytes (the magic number) go in last, so a transfer cut short is never used.
static uint32_t blobOff = 0, blobLen = 0;
static uint8_t blobMagic[4];
static bool beginBlob(uint32_t off, uint32_t len) {
  unmapAll();
  blobOff = off;
  blobLen = len;
  if (esp_partition_erase_range(part, off, 4096) == ESP_OK) return true;   // old one is gone now
  mapAll();
  return false;
}
static bool writeBlob(uint32_t at, const uint8_t* data, uint32_t n) {
  if (at + n > blobLen) return false;
  for (uint32_t sec = (at + 4095) & ~0xFFFu; sec < at + n; sec += 4096)
    if (sec && esp_partition_erase_range(part, blobOff + sec, 4096) != ESP_OK) return false;
  if (at == 0) {
    if (n <= 4) return false;
    memcpy(blobMagic, data, 4);
    return esp_partition_write(part, blobOff + 4, data + 4, n - 4) == ESP_OK;
  }
  return esp_partition_write(part, blobOff + at, data, n) == ESP_OK;
}
static bool endBlob(bool complete) {
  if (complete) complete = esp_partition_write(part, blobOff, blobMagic, 4) == ESP_OK;
  else esp_partition_erase_range(part, blobOff, 4096);
  mapAll();
  return complete;
}
static bool beginAnim(uint32_t len) {
  return len >= sizeof(AnimHdr) && len <= animMax() && beginBlob(ANIM_OFF, len);
}
static bool endAnim(bool complete) {
  return endBlob(complete) && anim() != nullptr;
}
static bool removeAnim() {
  if (!animMax()) return false;
  unmapAll();
  bool good = esp_partition_erase_range(part, ANIM_OFF, 4096) == ESP_OK;
  mapAll();
  return good;
}

// ---------------------------------------------------------------- the user's fonts
static const uint32_t FONT_OFF = ICON2_OFF + (NUM_ICONS - ICONS_LO) * ICON_SLOT;   // 0x165000
static bool     bigStore()  { return animMax() > 0; }                       // the knob
static uint32_t fontMax()   { return bigStore() ? 0x33000 : 0x1B000; }     // bytes per slot
static int      fontSlots() {
  if (!part || !hiIcons || part->size < FONT_OFF + fontMax()) return 0;
  return bigStore() ? 3 : 1;
}
static uint32_t fontAt(int slot) { return FONT_OFF + slot * fontMax(); }

// The font in a slot if it's complete and made for this screen, else nullptr.
static const uint8_t* font(int slot, char* name = nullptr) {
  if (!map || slot < 0 || slot >= fontSlots()) return nullptr;
  const uint8_t* p = map + fontAt(slot);
  return fontpack::check(p, fontMax(), HW_FONT_SCALE, name) ? p : nullptr;
}
static bool beginFont(int slot, uint32_t len) {
  return slot >= 0 && slot < fontSlots() && len > 64 && len <= fontMax() && beginBlob(fontAt(slot), len);
}
static bool endFont(int slot, bool complete) {
  return endBlob(complete) && font(slot) != nullptr;
}
static bool removeFont(int slot) {
  if (slot < 0 || slot >= fontSlots()) return false;
  unmapAll();
  bool good = esp_partition_erase_range(part, fontAt(slot), 4096) == ESP_OK;
  mapAll();
  return good;
}

}  // namespace assets
