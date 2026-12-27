// MTG Commander Dial - firmware for the M5Stack Dial
//
// Solo mode:  one dial tracks you vs. 1-5 generic opponents.
// Pod mode:   every player has a dial; dials with the same pod code find each
//             other over ESP-NOW (no Wi-Fi network), share life, turns, monarch,
//             initiative and day/night, and send attacks to each other.
// Watch mode: a spectator dial that follows a pod without playing.
//
// Controls
//   Turn ring          change the value on the current page
//   Swipe left/right   next / previous page (title card flashes first)
//   Click button       page picker: turn to browse, click or tap to open
//   Hold button        end game: pick the winner, draw or just reset
//   Tap bottom pill    undo (shows for 6 s after a change); hold bottom = undo any time
//   Hold left/right    on the Life page: -10 / +10, repeating while held

#include <Arduino.h>
#include "hw.h"             // M5Stack Dial or Waveshare knob: screen, knob, touch, power
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_arduino_version.h>
#include <Preferences.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Update.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFiClientSecure.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <functional>
#include "web_page.h"
#include "assets.h"

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif
#ifndef FW_BOARD
#define FW_BOARD HW_BOARD_ID
#endif

// ======================= Tunables =======================
static const int      ENC_DIV          = hw::ENC_DIV;   // encoder counts per click
static const int      ENC_DIR          = hw::ENC_DIR;   // -1 if clockwise counts down
static const uint8_t  ESPNOW_CHANNEL   = 1;
static const uint32_t BROADCAST_MS     = 1000;
static const uint32_t SEND_THROTTLE_MS = 120;
static const uint32_t PEER_TIMEOUT_MS  = 8000;
static const uint32_t SAVE_DELAY_MS    = 2000;
static const uint32_t DELTA_SHOW_MS    = 1500;
static const uint32_t HOLD_MS          = 800;
static const uint32_t TOAST_MS         = 2500;
static const uint32_t TITLE_MS         = 700;
static const uint32_t PICKER_MS        = 8000;
static const int      SWIPE_MIN        = 40;
static const uint32_t UNDO_GROUP_MS    = 1500;  // changes closer together than this undo as one
static const uint32_t UNDO_PILL_MS     = 6000;
static const uint32_t HOLD_REPEAT_MS   = 600;
static const uint32_t SPIN_MS          = 2000;
static const int      MAX_OPP          = 5;
static const int      MAX_PIDS         = MAX_OPP + 1;
static const int      CMD_LETHAL       = 21;
static const int      POISON_LETHAL    = 10;
static const int      NAME_LEN         = 8;
static const int      UNDO_MAX         = 12;
static const int      HIST_MAX         = 10;
static const int      HIST_PTS         = 32;
static const int      LIFE_LOG_MAX     = 64;
static const int      ZONE_TOP         = 80;    // taps above this are "top"
static const int      ZONE_BOTTOM      = 176;   // taps below this are "bottom"

// Idle
static const uint8_t  IDLE_MINUTES[4]  = {0, 15, 30, 60};
static const uint8_t  TURN_LIMITS[6]   = {0, 1, 2, 3, 5, 10};  // minutes, 0 = count up
static const uint32_t DIM_MS           = 2UL * 60UL * 1000UL;
static const uint32_t SLEEP_WARN_MS    = 60UL * 1000UL;
static const uint8_t  DIM_PERCENT      = 15;

// ======================= Colors =======================
static constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static const uint16_t C_BG     = rgb(0, 0, 0);
static const uint16_t C_TEXT   = rgb(255, 255, 255);
static const uint16_t C_DIM    = rgb(130, 130, 130);
static const uint16_t C_TRACK  = rgb(45, 45, 45);
static const uint16_t C_GOOD   = rgb(60, 220, 90);
static const uint16_t C_BAD    = rgb(240, 60, 50);
static const uint16_t C_WARN   = rgb(250, 180, 40);
static const uint16_t C_GOLD   = rgb(245, 200, 70);
static const uint16_t C_POISON = rgb(120, 230, 60);
static const uint16_t C_HEAL   = rgb(80, 200, 240);

static const int NUM_SEATS = 6;
static const uint16_t SEAT_COLORS[NUM_SEATS] = {
  rgb(230, 50, 50), rgb(50, 120, 240), rgb(40, 190, 80),
  rgb(240, 200, 40), rgb(160, 80, 220), rgb(230, 230, 230)
};
static const char* SEAT_NAMES[NUM_SEATS] = {"Red", "Blue", "Green", "Yellow", "Purple", "White"};

// ======================= Settings =======================
enum : uint8_t { MODE_SOLO = 0, MODE_TABLE = 1, MODE_POD = 2, MODE_WATCH = 3 };
static const uint8_t SETTINGS_VER = 5;   // 5: counter mask + room for decks
struct Settings {
  uint8_t ver;
  uint8_t startLife;
  uint8_t mode;
  uint8_t seat;       // color; also your place in turn order
  uint8_t oppCount;   // solo only
  uint8_t sound;
  uint8_t bright;
  uint8_t idle;       // index into IDLE_MINUTES
  uint8_t pod;        // pod code 1-99
  uint8_t partner;    // you have partner commanders
  uint8_t lifeView;   // 0 classic, 1 ring
  uint8_t turnLimit;  // index into TURN_LIMITS
  char    name[NAME_LEN + 1];
  uint32_t ctrMask;   // which counters get a page (all for now; decks will set this later)
  uint8_t  deck;      // reserved for deck profiles
  uint8_t  font;      // 0 classic, 1.. built-in, FONT_CUSTOM.. the user's own
  uint8_t  reserved[14];
};
static Settings settings = {SETTINGS_VER, 40, MODE_SOLO, 0, 3, 1, 160, 2, 1, 0, 0, 0, "", 0xFFFFFFFFu, 0, 0, {0}};

struct SettingsV4 {   // previous layout, upgraded in loadAll()
  uint8_t ver, startLife, mode, seat, oppCount, sound, bright, idle, pod, partner, lifeView, turnLimit;
  char    name[NAME_LEN + 1];
};

static bool isPod()     { return settings.mode == MODE_POD; }
static bool isWatch()   { return settings.mode == MODE_WATCH; }
static bool isTable()   { return settings.mode == MODE_TABLE; }
static bool usesRadio() { return settings.mode == MODE_POD || settings.mode == MODE_WATCH; }
static bool localOpps() { return settings.mode == MODE_SOLO || settings.mode == MODE_TABLE; }  // opponents live on this dial
static const char* modeName() {
  switch (settings.mode) { case MODE_TABLE: return "Table"; case MODE_POD: return "Pod"; case MODE_WATCH: return "Watch"; default: return "Solo"; }
}

// ======================= Fonts =======================
static const uint8_t FONT_CUSTOM = 64;   // settings.font: 64 + slot

static const uint8_t* fontPackFor(uint8_t id, char* name = nullptr) {
  if (id >= FONT_CUSTOM) return assets::font(id - FONT_CUSTOM, name);
  if (id == 0 || id > fontpack::numBuiltin()) return nullptr;
  const uint8_t* p = fontpack::builtinPack(id - 1);
  return fontpack::check(p, 0xFFFFFFFFu, HW_FONT_SCALE, name) ? p : nullptr;
}
static bool fontExists(uint8_t id) { return id == 0 || fontPackFor(id); }
static uint8_t nextFont(uint8_t id, int dir) {   // classic, the built-in ones, then the user's
  const int nb = fontpack::numBuiltin(), n = 1 + nb + assets::fontSlots();
  int i = id >= FONT_CUSTOM ? 1 + nb + id - FONT_CUSTOM : id;
  for (int k = 0; k < n; k++) {
    i = (i + dir + n) % n;
    uint8_t c = (uint8_t)(i <= nb ? i : FONT_CUSTOM + i - nb - 1);
    if (fontExists(c)) return c;
  }
  return 0;
}
static void fontName(uint8_t id, char* out) {   // out: 16 bytes
  if (!fontPackFor(id, out)) strcpy(out, "Classic");
}
// Picks up a new choice, and stored fonts that moved after something was sent over USB.
static void syncFont() {
  static int cur = -1;
  static uint32_t gen = 0;
  if (cur == settings.font && gen == assets::mapGen) return;
  cur = settings.font;
  gen = assets::mapGen;
  fontpack::use(fontPackFor(settings.font));
}
// The chosen typeface's version of one of the classic fonts.
static const lgfx::IFont* styled(const lgfx::IFont* f, float& size) {
  syncFont();
  if (!fontpack::active()) return f;
  if (f == &fonts::FreeSans9pt7b)      return fontpack::font(fontpack::SMALL);
  if (f == &fonts::FreeSansBold9pt7b)  return fontpack::font(fontpack::SMALL_BOLD);
  if (f == &fonts::FreeSansBold12pt7b) return fontpack::font(fontpack::MEDIUM);
  if (f == &fonts::FreeSansBold18pt7b) return fontpack::font(fontpack::LARGE);
  if (f == &fonts::Font7) { size *= 0.5f; return fontpack::font(fontpack::DIGITS); }   // made for size 2
  return f;
}

// ======================= Counters =======================
// One table drives the Counters pages, the Life-page pills and the custom-icon slots.
// To add a counter: add it to the enum AND the table (same place), give it an unused icon slot.
enum : uint8_t {
  CT_ENERGY, CT_EXP, CT_TREASURE, CT_FOOD, CT_GOLD, CT_CLUE, CT_BLOOD, CT_MAP, CT_POWERSTONE,
  CT_TICKET, CT_SPEED, CT_RING, CT_STORM, CT_RAD, CT_TAX, CT_BLESS, NUM_PCTR
};
enum : uint8_t { CF_TURN = 1, CF_FLAG = 2, CF_TAX = 4 };   // resets each turn / yes-no / commander tax
struct CtrDef {
  const char* name;
  const char* tag;    // short label on the Life page
  uint16_t    color;
  int16_t     max;
  uint8_t     flags;
  int8_t      icon;   // custom icon slot (see assets.h)
};
static const CtrDef CTRS[NUM_PCTR] = {
  {"Energy",          "E",  rgb(250, 180, 40),  999, 0,       5},
  {"Experience",      "XP", rgb(170, 110, 240), 999, 0,       6},
  {"Treasure",        "T",  rgb(245, 200, 70),  999, 0,       7},
  {"Food",            "F",  rgb(120, 200, 90),  999, 0,       8},
  {"Gold",            "G",  rgb(255, 215, 0),   999, 0,       9},
  {"Clue",            "CL", rgb(100, 190, 230), 999, 0,       16},
  {"Blood",           "BL", rgb(210, 50, 60),   999, 0,       17},
  {"Map",             "MP", rgb(210, 170, 110), 999, 0,       18},
  {"Powerstone",      "PW", rgb(150, 160, 210), 999, 0,       19},
  {"Ticket",          "TK", rgb(240, 110, 170), 999, 0,       20},
  {"Speed",           "SP", rgb(255, 90, 60),   4,   0,       21},
  {"Ring tempts you", "RG", rgb(230, 190, 80),  4,   0,       22},
  {"Storm",           "S",  rgb(80, 160, 250),  999, CF_TURN, 10},
  {"Radiation",       "R",  rgb(150, 230, 60),  999, 0,       11},
  {"Commander tax",   "TX", rgb(200, 200, 200), 99,  CF_TAX,  23},
  {"City's Blessing", "",   rgb(245, 200, 70),  1,   CF_FLAG, 4},
};
static int ctrMax(int c) { return CTRS[c].max; }

// Shared by the table (own page in the Table section)
enum : uint8_t { SH_MONARCH, SH_INIT, SH_DAYNIGHT, NUM_SHARED };
static const char* SHARED_NAMES[NUM_SHARED] = {"Monarch", "Initiative", "Day / Night"};
static const uint16_t SHARED_COLORS[NUM_SHARED] = {rgb(245, 200, 70), rgb(250, 140, 60), rgb(120, 170, 255)};

// ======================= Game state =======================
static const uint8_t PID_NONE = 0xFF;  // pid: 0 = this dial, 1..5 = opponent slot + 1
static const uint8_t GAME_VER = 6;   // 6: full counter list
struct Game {
  uint8_t  ver;
  uint32_t gameId;
  uint16_t gameNo;               // goes up by one every new game; a dial that missed a reset catches up
  int16_t  life;
  uint8_t  poison;
  uint8_t  cmd[MAX_OPP][2];      // commander damage from each opponent's commander 1 and 2
  int16_t  ctr[NUM_PCTR];
  uint8_t  oppUsed[MAX_OPP];
  uint8_t  oppMac[MAX_OPP][6];
  uint8_t  oppSeat[MAX_OPP];
  char     oppName[MAX_OPP][NAME_LEN + 1];
  uint8_t  oppPartner[MAX_OPP];
  uint8_t  monarch, initiative, dayNight;   // dayNight: 0 neither, 1 day, 2 night
  uint16_t monarchSeq, initSeq, dnSeq;
  uint8_t  active, first;
  uint16_t round, turnSeq;
  uint32_t elapsedMs;            // game clock saved at last save
  uint32_t turnStartMs;          // game clock when the current turn began
  uint32_t totalMs[MAX_PIDS];    // time each player has spent on their turns
  uint8_t  logN;
  int16_t  lifeLog[LIFE_LOG_MAX];  // your life at each turn change, for the history chart
  // Table mode: opponents tracked on this dial
  int16_t  tLife[MAX_OPP];
  uint8_t  tPoison[MAX_OPP];
  uint8_t  tCmd[MAX_OPP][2];       // your commander damage to them
  // Turn order, set by the dial that started the game (host): colors in seat order
  uint8_t  host;
  uint8_t  order[NUM_SEATS];
  uint8_t  orderN;
  uint16_t orderSeq;
};
static Game game;
static uint32_t elapsedBase = 0;   // millis() at the last save/load

struct OppLive {
  int16_t  life;
  uint8_t  poison;
  uint8_t  dead;
  uint32_t lastSeen;
  bool     seen;
};
static OppLive live[MAX_OPP];

// ======================= History =======================
enum : uint8_t { RES_NONE = 0, RES_WIN = 1, RES_DRAW = 2 };
struct HistRec {
  uint16_t gameNo;
  uint8_t  result;
  uint8_t  youWon;
  char     winner[NAME_LEN + 1];
  uint8_t  rounds;
  uint8_t  players;
  uint16_t minutes;
  int16_t  finalLife;
  uint8_t  startLife;
  uint8_t  nPts;
  int16_t  pts[HIST_PTS];
};
static const uint8_t HIST_VER = 1;
struct HistStore {
  uint8_t  ver;
  uint8_t  count;
  uint8_t  head;
  uint16_t games;
  uint16_t wins;
  HistRec  recs[HIST_MAX];
};
static HistStore hist;

// ======================= UI state =======================
enum Page : uint8_t { P_LIFE, P_CMD, P_ATTACK, P_POISON, P_COUNTER, P_SHARED, P_TURN, P_TABLE, P_HISTORY, P_SETTINGS };
// Sections: click + turn picks one; swipe moves between its pages (and wraps around).
enum Section : uint8_t { SEC_DAMAGE, SEC_COUNTERS, SEC_TABLE, SEC_GAME, SEC_SETTINGS, NUM_SEC };
static const char* SEC_NAMES[NUM_SEC] = {"Damage", "Counters", "Table", "Game", "Settings"};
struct PageRef { Page pg; uint8_t arg; };   // arg: counter index (P_COUNTER) or settings group (P_SETTINGS)
static const int MAX_SEC_PAGES = 24;
enum : uint8_t { SG_PLAYER, SG_GAME, SG_DISPLAY, SG_CONNECT, NUM_SG };
static const char* SG_NAMES[NUM_SG] = {"Player", "Game", "Display", "Wi-Fi & Update"};
enum SetItem : uint8_t { S_START, S_MODE, S_POD, S_SEAT, S_NAME, S_PARTNER, S_OPPS, S_VIEW, S_TURN,
                         S_SOUND, S_BRIGHT, S_IDLE, S_BG, S_WIFI, S_UPDATE, S_FONT, S_COUNT };

static int      pageIdx      = 0;      // page within the current section
static int      secIdx       = SEC_DAMAGE;
static int      secPage[NUM_SEC] = {0};  // last page used in each section
static int      sharedSel    = 0;      // Monarch / Initiative / Day-Night on the shared page
enum : uint8_t { NET_NONE, NET_SETUP, NET_UPDATE };
static uint8_t  netRequest = NET_NONE;
static uint8_t  netMode    = NET_NONE;
static bool     setupForUpdate = false;   // Wi-Fi page opened by Settings > Update
static int8_t   bgSel      = -1;      // Life-page background slot, -1 = none
static int      cmdIdx       = 0;
static uint8_t  cmdK         = 0;      // which of that opponent's commanders
static int      setItem      = S_START;
static int      histSel      = 0;
static bool     dirty        = true;
static long     lastDet      = 0;
static int      deltaVal     = 0;
static uint32_t deltaAt      = 0;
static Page     deltaPage    = P_LIFE;
static uint32_t gameSaveAt   = 0;
static uint32_t setSaveAt    = 0;
static uint32_t lastPeriodic = 0;

static char     toastText[32] = "";
static uint16_t toastColor    = 0xFFFF;
static uint32_t toastUntil    = 0;

static bool     pickerOpen   = false;
static int      pickerIdx    = 0;
static uint32_t pickerAt     = 0;
static uint32_t titleUntil   = 0;

static bool     endOpen      = false;  // end-game screen
static int      endSel       = 0;

static bool     nameEditing  = false;
static int      namePos      = 0;
static char     nameBuf[NAME_LEN + 1];
static const char NAME_CHARS[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-'";

// Color picker shown when you join a pod: only colors nobody else has
static bool     colorPicking = false;
static int      colorSel     = 0;
static uint32_t podChangedAt = 0;   // joined / changed pod code: open the color screen shortly after

// Turn order screen (host): place colors seat by seat
static bool     orderOpen    = false;
static int      orderPos     = 0;
static int      orderCand    = 0;
static uint8_t  orderPicked[NUM_SEATS];

// Table mode: which row the ring edits on the Table page
static uint8_t  tableSel     = PID_NONE;
static bool     tableEditPsn = false;

static bool     spinning     = false;
static uint32_t spinUntil    = 0;
static uint32_t spinTickAt   = 0;
static int      spinShow     = 0;

static int      holdDir      = 0;      // Life page hold: -10 / +10
static uint32_t holdNextAt   = 0;
static bool     timeUpAlerted = false;

// Attack page
enum : uint8_t { AT_DMG, AT_CMD, AT_INFECT, AT_HEAL, NUM_AT };
static uint8_t  atkType      = AT_DMG;
static uint8_t  atkK         = 0;      // which of your commanders
static bool     atkLifelink  = false;
static uint8_t  atkMask      = 0;      // bit i = opponent slot i targeted
static int      atkAmt       = 0;

// Idle
static uint32_t lastInput    = 0;
static uint32_t lastActivity = 0;
static bool     screenDimmed = false;
static bool     sleepWarned  = false;
static bool     usbPowered   = false;

static hw::Canvas  canvas;   // 240x240 layout; 360x360 pixels on the Waveshare knob
static Preferences prefs;

// ======================= Undo =======================
// Each entry records what changed, not a snapshot, so undo doesn't wipe out
// changes other dials made in the meantime.
struct UndoEntry {
  int16_t  dLife;
  int16_t  dPoison;
  int16_t  dCmd[MAX_OPP][2];
  int16_t  dCtr[NUM_PCTR];
  int16_t  dTLife[MAX_OPP];        // Table mode opponents
  int16_t  dTPoison[MAX_OPP];
  int16_t  dTCmd[MAX_OPP][2];
  uint32_t seq;   // non-zero: this was an attack you sent; undo reverses it on the targets
};
static UndoEntry undoStack[UNDO_MAX];
static int       undoN         = 0;
static uint32_t  lastChangeAt  = 0;
static uint32_t  undoPillUntil = 0;

// ======================= ESP-NOW =======================
static const uint16_t PKT_MAGIC = 0x4D44;
static const uint8_t  PKT_VER   = 4;   // all dials in a pod must run the same version
enum : uint8_t { PKT_STATE = 1, PKT_RESET = 2, PKT_ATTACK = 3, PKT_UNDO = 4 };

struct __attribute__((packed)) Packet {
  uint16_t magic;
  uint8_t  ver;
  uint8_t  type;
  uint8_t  pod;
  uint32_t gameId;
  uint16_t gameNo;
  uint8_t  seat;
  char     name[NAME_LEN + 1];
  // state
  int16_t  life;
  uint8_t  poison;
  uint8_t  dead;
  uint8_t  startLife;
  uint8_t  partner;
  uint8_t  monarch[6];
  uint16_t monarchSeq;
  uint8_t  initiative[6];
  uint16_t initSeq;
  uint8_t  dayNight;
  uint16_t dnSeq;
  uint8_t  active[6];
  uint8_t  first[6];
  uint16_t round;
  uint16_t turnSeq;
  // attack / undo
  uint8_t  target[6];
  uint8_t  atype;
  uint8_t  cmdIdx;
  uint8_t  lifelink;
  int16_t  amount;
  uint32_t seq;
  // reset
  uint8_t  winner[6];
  uint8_t  result;
  // host + turn order
  uint8_t  host[6];
  uint8_t  order[NUM_SEATS];
  uint8_t  orderN;
  uint16_t orderSeq;
};
struct RxItem {
  uint8_t mac[6];
  Packet  p;
};

static const uint8_t BCAST[6]    = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t ZERO_MAC[6] = {0, 0, 0, 0, 0, 0};
static QueueHandle_t rxQ      = nullptr;
static bool          radioOn  = false;
static bool          wantSend = false;
static uint32_t      lastSend = 0;
static uint8_t       myMac[6] = {0};

static uint32_t seenSeq[16] = {0};
static int      seenSeqPos  = 0;
static bool seqSeen(uint32_t s) {
  for (int i = 0; i < 16; i++) if (seenSeq[i] == s) return true;
  seenSeq[seenSeqPos] = s;
  seenSeqPos = (seenSeqPos + 1) % 16;
  return false;
}

// Attacks applied to us, so the sender's undo can reverse them
struct Applied { uint32_t seq; uint8_t slot, type, k; int16_t amt; };
static Applied applied[16];
static int     appliedPos = 0;

static void handleRaw(const uint8_t* mac, const uint8_t* data, int len) {
  if (!rxQ || len != (int)sizeof(Packet)) return;
  RxItem it;
  memcpy(it.mac, mac, 6);
  memcpy(&it.p, data, sizeof(Packet));
  if (it.p.magic != PKT_MAGIC || it.p.ver != PKT_VER) return;
  xQueueSend(rxQ, &it, 0);
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void onRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  handleRaw(info->src_addr, data, len);
}
#else
static void onRecv(const uint8_t* mac, const uint8_t* data, int len) {
  handleRaw(mac, data, len);
}
#endif

static void startRadio() {
  if (radioOn) return;
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) return;
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = ESPNOW_CHANNEL;  // ifidx left at 0 = station interface
  peer.encrypt = false;
  esp_now_add_peer(&peer);
  WiFi.macAddress(myMac);
  radioOn  = true;
  lastSend = 0;
}

static void stopRadio() {
  if (!radioOn) return;
  esp_now_deinit();
  WiFi.mode(WIFI_OFF);
  radioOn = false;
}

static void sendPacket(const Packet& p, int times) {
  if (!radioOn) return;
  for (int i = 0; i < times; i++) {
    esp_now_send(BCAST, (const uint8_t*)&p, sizeof(p));
    if (times > 1) delay(8);
  }
}

// ======================= Players =======================
static int oppCount() {
  if (localOpps()) return settings.oppCount;
  int n = 0;
  while (n < MAX_OPP && game.oppUsed[n]) n++;
  return n;
}

static uint8_t oppSeatOf(int i) {
  if (localOpps()) return (uint8_t)((settings.seat + 1 + i) % NUM_SEATS);
  return game.oppSeat[i] < NUM_SEATS ? game.oppSeat[i] : (uint8_t)NUM_SEATS;  // NUM_SEATS = still choosing
}
static uint16_t seatColor(uint8_t s) { return s < NUM_SEATS ? SEAT_COLORS[s] : C_DIM; }
static const char* seatName(uint8_t s) { return s < NUM_SEATS ? SEAT_NAMES[s] : "Choosing"; }
static uint16_t oppColor(int i) { return seatColor(oppSeatOf(i)); }

static void oppName(int i, char* out, size_t sz) {
  if (localOpps()) snprintf(out, sz, "Opp %d", i + 1);
  else if (game.oppName[i][0]) snprintf(out, sz, "%s", game.oppName[i]);
  else snprintf(out, sz, "%s", seatName(oppSeatOf(i)));
}

static bool oppOnline(int i) {
  if (localOpps()) return true;
  return live[i].seen && (millis() - live[i].lastSeen) < PEER_TIMEOUT_MS;
}

static bool oppHasPartner(int i) {
  if (localOpps()) return true;  // no way to know; allow a second commander
  return game.oppPartner[i] != 0;
}

static bool isDead() {
  if (game.life <= 0 || game.poison >= POISON_LETHAL) return true;
  int n = oppCount();
  for (int i = 0; i < n; i++)
    if (game.cmd[i][0] >= CMD_LETHAL || game.cmd[i][1] >= CMD_LETHAL) return true;
  return false;
}

static void pidName(uint8_t pid, char* out, size_t sz) {
  if (pid == PID_NONE) snprintf(out, sz, "Nobody");
  else if (pid == 0) snprintf(out, sz, "You");
  else oppName(pid - 1, out, sz);
}
static uint16_t pidColor(uint8_t pid) {
  if (pid == 0) return SEAT_COLORS[settings.seat];
  if (pid == PID_NONE || pid > MAX_OPP) return C_DIM;
  return oppColor(pid - 1);
}
static uint8_t pidSeat(uint8_t pid) { return pid == 0 ? settings.seat : oppSeatOf(pid - 1); }
static uint8_t pidSeatRaw(uint8_t pid) { return pidSeat(pid); }
static bool tableOppDead(int i) {
  return game.tLife[i] <= 0 || game.tPoison[i] >= POISON_LETHAL ||
         game.tCmd[i][0] >= CMD_LETHAL || game.tCmd[i][1] >= CMD_LETHAL;
}
static bool pidDead(uint8_t pid) {
  if (pid == 0) return isDead();
  if (pid == PID_NONE || pid > MAX_OPP) return true;
  if (isTable()) return tableOppDead(pid - 1);
  if (localOpps()) return false;
  return live[pid - 1].dead != 0;
}
static uint8_t pidSeatRaw(uint8_t pid);
// Position in the host's turn order; colors not placed yet go after, by color
static int orderRank(uint8_t pid) {
  uint8_t s = pidSeatRaw(pid);
  if (s >= NUM_SEATS) return 200;
  for (int k = 0; k < game.orderN; k++) if (game.order[k] == s) return k;
  return 100 + s;
}

// Players in turn order: the host's order if set, otherwise by color.
static int participants(uint8_t* out, bool aliveOnly) {
  int n = 0;
  if (!isWatch()) out[n++] = 0;
  int oc = oppCount();
  for (int i = 0; i < oc; i++) out[n++] = (uint8_t)(i + 1);
  if (aliveOnly) {
    int m = 0;
    for (int k = 0; k < n; k++) if (!pidDead(out[k])) out[m++] = out[k];
    n = m;
  }
  for (int a = 1; a < n; a++) {
    uint8_t v = out[a];
    int b = a - 1;
    while (b >= 0 && (orderRank(out[b]) > orderRank(v) || (orderRank(out[b]) == orderRank(v) && out[b] > v))) {
      out[b + 1] = out[b];
      b--;
    }
    out[b + 1] = v;
  }
  return n;
}

static int findOrAssignSlot(const uint8_t* mac) {
  for (int i = 0; i < MAX_OPP; i++)
    if (game.oppUsed[i] && memcmp(game.oppMac[i], mac, 6) == 0) return i;
  for (int i = 0; i < MAX_OPP; i++) {
    if (!game.oppUsed[i]) {
      game.oppUsed[i] = 1;
      memcpy(game.oppMac[i], mac, 6);
      return i;
    }
  }
  return -1;
}

static void pidToMac(uint8_t pid, uint8_t* out) {
  if (pid == 0) memcpy(out, myMac, 6);
  else if (pid >= 1 && pid <= MAX_OPP && game.oppUsed[pid - 1]) memcpy(out, game.oppMac[pid - 1], 6);
  else memset(out, 0, 6);
}
static uint8_t macToPid(const uint8_t* mac) {
  if (memcmp(mac, ZERO_MAC, 6) == 0) return PID_NONE;
  if (memcmp(mac, myMac, 6) == 0) return 0;
  int s = findOrAssignSlot(mac);
  return s < 0 ? PID_NONE : (uint8_t)(s + 1);
}

// ======================= Small helpers =======================
static uint32_t gameClock() { return game.elapsedMs + (millis() - elapsedBase); }

static void fmtMs(uint32_t ms, char* out, size_t sz) {
  unsigned long s = ms / 1000UL;
  if (s >= 3600UL) snprintf(out, sz, "%lu:%02lu:%02lu", s / 3600UL, (s / 60UL) % 60UL, s % 60UL);
  else snprintf(out, sz, "%lu:%02lu", s / 60UL, s % 60UL);
}

static void scheduleGameSave() { gameSaveAt = millis() + SAVE_DELAY_MS; if (!gameSaveAt) gameSaveAt = 1; }
static void scheduleSetSave()  { setSaveAt  = millis() + SAVE_DELAY_MS; if (!setSaveAt)  setSaveAt  = 1; }

static void stateChanged() {
  dirty    = true;
  wantSend = true;
  scheduleGameSave();
}

static void showToast(const char* text, uint16_t color) {
  strncpy(toastText, text, sizeof(toastText) - 1);
  toastText[sizeof(toastText) - 1] = 0;
  toastColor = color;
  toastUntil = millis() + TOAST_MS;
  dirty = true;
}

static void beep(int freq, int ms) { if (settings.sound) hw::tone(freq, ms); }

static void logLife() {
  if (game.logN >= LIFE_LOG_MAX) {  // full: keep every other point
    for (int i = 0; i < LIFE_LOG_MAX / 2; i++) game.lifeLog[i] = game.lifeLog[i * 2];
    game.logN = LIFE_LOG_MAX / 2;
  }
  game.lifeLog[game.logN++] = game.life;
}

// ======================= Pages =======================
static int buildSection(int sec, PageRef* out) {
  int n = 0;
  switch (sec) {
    case SEC_DAMAGE:
      if (isWatch()) break;
      out[n++] = {P_LIFE, 0};
      out[n++] = {P_CMD, 0};
      out[n++] = {P_POISON, 0};
      if (isPod() || isTable()) out[n++] = {P_ATTACK, 0};
      break;
    case SEC_COUNTERS:
      if (isWatch()) break;
      for (int c = 0; c < NUM_PCTR && n < MAX_SEC_PAGES; c++)
        if (settings.ctrMask & (1UL << c)) out[n++] = {P_COUNTER, (uint8_t)c};
      break;
    case SEC_TABLE:
      if (usesRadio() || isTable()) out[n++] = {P_TABLE, 0};
      out[n++] = {P_TURN, 0};
      if (!isWatch()) out[n++] = {P_SHARED, 0};
      break;
    case SEC_GAME:
      out[n++] = {P_HISTORY, 0};
      break;
    case SEC_SETTINGS:
      for (int g = 0; g < NUM_SG; g++)
        if (!(g == SG_PLAYER && isWatch())) out[n++] = {P_SETTINGS, (uint8_t)g};
      break;
  }
  return n;
}

static bool sectionVisible(int sec) { PageRef r[MAX_SEC_PAGES]; return buildSection(sec, r) > 0; }

static PageRef currentRef(int* countOut = nullptr) {
  PageRef pages[MAX_SEC_PAGES];
  int n = buildSection(secIdx, pages);
  for (int k = 0; n == 0 && k < NUM_SEC; k++) {   // this section is empty in this mode: use the next
    secIdx = (secIdx + 1) % NUM_SEC;
    pageIdx = 0;
    n = buildSection(secIdx, pages);
  }
  if (pageIdx >= n) pageIdx = 0;
  if (countOut) *countOut = n;
  return pages[pageIdx];
}
static Page currentPage(int* countOut = nullptr) { return currentRef(countOut).pg; }
static int  pageArg() { return currentRef().arg; }

static void goToPage(int idx, bool flashTitle) {
  int n; currentRef(&n);
  pageIdx = ((idx % n) + n) % n;
  secPage[secIdx] = pageIdx;
  titleUntil = flashTitle ? millis() + TITLE_MS : 0;
  dirty = true;
}

static void goToSection(int sec) {
  secPage[secIdx] = pageIdx;
  secIdx = sec;
  pageIdx = secPage[sec];
  int n; currentRef(&n);
  titleUntil = n > 1 ? millis() + TITLE_MS : 0;   // name the page you landed on
  dirty = true;
}

static int nextVisibleSection(int from, int dir) {
  for (int k = 1; k <= NUM_SEC; k++) {
    int sct = (((from + dir * k) % NUM_SEC) + NUM_SEC) % NUM_SEC;
    if (sectionVisible(sct)) return sct;
  }
  return from;
}

static bool titleShowing() { return titleUntil && (int32_t)(millis() - titleUntil) < 0; }

static bool pageAllowsUndo(Page pg) {
  return pg == P_LIFE || pg == P_CMD || pg == P_ATTACK || pg == P_POISON || pg == P_COUNTER ||
         (pg == P_TABLE && isTable());
}
// The tappable pill only appears where the bottom of the screen is otherwise free.
// On Attack and Counters, hold the bottom of the screen to undo instead.
static bool pillPage(Page pg) { return pg == P_LIFE || pg == P_CMD || pg == P_POISON; }
static bool undoPillShowing() {
  return undoN > 0 && undoPillUntil && (int32_t)(millis() - undoPillUntil) < 0 && pillPage(currentPage());
}

static void noteDelta(int d) {
  Page pg = currentPage();
  if (millis() - deltaAt > DELTA_SHOW_MS || deltaPage != pg) deltaVal = 0;
  deltaVal += d;
  deltaAt   = millis();
  deltaPage = pg;
}

// ======================= Packets out =======================
static Packet makePacket(uint8_t type) {
  Packet p;
  memset(&p, 0, sizeof(p));
  p.magic      = PKT_MAGIC;
  p.ver        = PKT_VER;
  p.type       = type;
  p.pod        = settings.pod;
  p.gameId     = game.gameId;
  p.gameNo     = game.gameNo;
  p.seat       = colorPicking ? 0xFF : settings.seat;
  strncpy(p.name, settings.name, NAME_LEN);
  p.life       = game.life;
  p.poison     = game.poison;
  p.dead       = isDead() ? 1 : 0;
  p.startLife  = settings.startLife;
  p.partner    = settings.partner;
  pidToMac(game.monarch, p.monarch);
  p.monarchSeq = game.monarchSeq;
  pidToMac(game.initiative, p.initiative);
  p.initSeq    = game.initSeq;
  p.dayNight   = game.dayNight;
  p.dnSeq      = game.dnSeq;
  pidToMac(game.active, p.active);
  pidToMac(game.first, p.first);
  p.round      = game.round;
  p.turnSeq    = game.turnSeq;
  pidToMac(game.host, p.host);
  memcpy(p.order, game.order, NUM_SEATS);
  p.orderN     = game.orderN;
  p.orderSeq   = game.orderSeq;
  return p;
}

static void sendState() { sendPacket(makePacket(PKT_STATE), 1); }

// ======================= Undo and changes =======================
static UndoEntry& undoEntry(bool fresh) {
  uint32_t now = millis();
  bool merge = !fresh && undoN > 0 && undoStack[undoN - 1].seq == 0 && now - lastChangeAt < UNDO_GROUP_MS;
  if (!merge) {
    if (undoN == UNDO_MAX) {
      memmove(&undoStack[0], &undoStack[1], sizeof(UndoEntry) * (UNDO_MAX - 1));
      undoN--;
    }
    memset(&undoStack[undoN], 0, sizeof(UndoEntry));
    undoN++;
  }
  lastChangeAt  = now;
  undoPillUntil = now + UNDO_PILL_MS;
  return undoStack[undoN - 1];
}

static void changeLife(int d) {
  int b = game.life;
  game.life = (int16_t)constrain(b + d, -999, 999);
  int a = game.life - b;
  if (!a) return;
  undoEntry(false).dLife += a;
  noteDelta(a);
  stateChanged();
}

static void changePoison(int d) {
  int b = game.poison;
  game.poison = (uint8_t)constrain(b + d, 0, 99);
  int a = game.poison - b;
  if (!a) return;
  undoEntry(false).dPoison += a;
  noteDelta(a);
  stateChanged();
}

static void changeCmd(int i, int k, int d) {
  int b = game.cmd[i][k];
  game.cmd[i][k] = (uint8_t)constrain(b + d, 0, 99);
  int a = game.cmd[i][k] - b;
  if (!a) return;
  game.life = (int16_t)(game.life - a);  // commander damage is also life loss
  UndoEntry& e = undoEntry(false);
  e.dCmd[i][k] += a;
  e.dLife -= a;
  noteDelta(a);
  stateChanged();
}

static void changeCtr(int c, int d) {
  int lim = ctrMax(c);
  int b = game.ctr[c];
  game.ctr[c] = (int16_t)constrain(b + d, 0, lim);
  int a = game.ctr[c] - b;
  if (!a) return;
  undoEntry(false).dCtr[c] += a;
  stateChanged();
}

// Table mode: change an opponent tracked on this dial
static void changeTLife(int i, int d) {
  int b = game.tLife[i];
  game.tLife[i] = (int16_t)constrain(b + d, -999, 999);
  int a = game.tLife[i] - b;
  if (!a) return;
  undoEntry(false).dTLife[i] += a;
  stateChanged();
}
static void changeTPoison(int i, int d) {
  int b = game.tPoison[i];
  game.tPoison[i] = (uint8_t)constrain(b + d, 0, 99);
  int a = game.tPoison[i] - b;
  if (!a) return;
  undoEntry(false).dTPoison[i] += a;
  stateChanged();
}

static void undoLast() {
  if (!undoN) { showToast("Nothing to undo", C_DIM); return; }
  UndoEntry e = undoStack[--undoN];
  game.life   = (int16_t)constrain(game.life - e.dLife, -999, 999);
  game.poison = (uint8_t)constrain((int)game.poison - e.dPoison, 0, 99);
  for (int i = 0; i < MAX_OPP; i++)
    for (int k = 0; k < 2; k++)
      game.cmd[i][k] = (uint8_t)constrain((int)game.cmd[i][k] - e.dCmd[i][k], 0, 99);
  for (int c = 0; c < NUM_PCTR; c++)
    game.ctr[c] = (int16_t)constrain(game.ctr[c] - e.dCtr[c], 0, ctrMax(c));
  for (int i = 0; i < MAX_OPP; i++) {
    game.tLife[i]   = (int16_t)constrain(game.tLife[i] - e.dTLife[i], -999, 999);
    game.tPoison[i] = (uint8_t)constrain((int)game.tPoison[i] - e.dTPoison[i], 0, 99);
    for (int k = 0; k < 2; k++)
      game.tCmd[i][k] = (uint8_t)constrain((int)game.tCmd[i][k] - e.dTCmd[i][k], 0, 99);
  }
  if (e.seq) {
    Packet p = makePacket(PKT_UNDO);
    p.seq = e.seq;
    sendPacket(p, 3);
  }
  undoPillUntil = undoN ? millis() + UNDO_PILL_MS : 0;
  lastChangeAt  = 0;  // next change starts a new group
  deltaVal      = 0;
  showToast("Undone", C_TEXT);
  stateChanged();
}

// ======================= Turns =======================
static void adoptTurn(uint8_t active, uint8_t first, uint16_t round, uint16_t seq) {
  uint32_t clk = gameClock();
  if (game.active < MAX_PIDS && game.round > 0) game.totalMs[game.active] += clk - game.turnStartMs;
  bool wasStart    = game.round == 0;
  game.active      = active;
  game.first       = first;
  game.round       = round;
  game.turnSeq     = seq;
  game.turnStartMs = clk;
  for (int c = 0; c < NUM_PCTR; c++) if (CTRS[c].flags & CF_TURN) game.ctr[c] = 0;   // storm etc. are per turn
  logLife();
  timeUpAlerted = false;
  char nm[16], msg[32];
  pidName(active, nm, sizeof(nm));
  if (wasStart && round >= 1) {
    snprintf(msg, sizeof(msg), "%s go%s first", nm, active == 0 ? "" : "es");
    showToast(msg, pidColor(active));
  } else if (active == 0 && !isWatch()) {
    showToast("Your turn", pidColor(0));
  }
  if (active == 0 && !isWatch()) beep(2600, 150);
  stateChanged();
}

static bool canPassTurn() {
  if (isWatch() || game.round == 0 || game.active == PID_NONE) return false;
  if (localOpps()) return true;
  if (game.active == 0) return true;
  return !oppOnline(game.active - 1);  // their dial is gone: anyone can move things along
}

static void passTurn() {
  uint8_t all[MAX_PIDS];
  int na = participants(all, false);
  if (na == 0) return;
  int pos = -1;
  for (int k = 0; k < na; k++) if (all[k] == game.active) pos = k;
  if (pos < 0) pos = 0;
  uint8_t next = PID_NONE;
  bool crossedFirst = false;
  for (int step = 1; step <= na; step++) {
    uint8_t c = all[(pos + step) % na];
    if (c == game.first) crossedFirst = true;
    if (!pidDead(c)) { next = c; break; }
  }
  if (next == PID_NONE) return;
  adoptTurn(next, game.first, (uint16_t)(game.round + (crossedFirst ? 1 : 0)), (uint16_t)(game.turnSeq + 1));
}

static void startSpin() {
  if (isWatch()) return;
  uint8_t ps[MAX_PIDS];
  if (participants(ps, true) == 0) return;
  spinning   = true;
  spinUntil  = millis() + SPIN_MS;
  spinTickAt = 0;
  spinShow   = 0;
  dirty = true;
}

static void updateSpin(uint32_t now) {
  if (!spinning) return;
  uint8_t ps[MAX_PIDS];
  int n = participants(ps, true);
  if (n == 0) { spinning = false; return; }
  if ((int32_t)(now - spinTickAt) >= 0) {
    spinShow = (spinShow + 1) % n;
    spinTickAt = now + 110;
    beep(3000, 5);
    dirty = true;
  }
  if ((int32_t)(now - spinUntil) >= 0) {
    spinning = false;
    uint8_t chosen = ps[esp_random() % n];
    adoptTurn(chosen, chosen, 1, (uint16_t)(game.turnSeq + 1));
  }
}

// Shared tokens: monarch / initiative go to one player (or nobody)
static void cycleHolder(uint8_t& holder, uint16_t& seq, int dir) {
  uint8_t ps[MAX_PIDS];
  int n = participants(ps, false);
  int cur = 0;  // 0 = nobody
  for (int k = 0; k < n; k++) if (ps[k] == holder) cur = k + 1;
  int idx = ((cur + dir) % (n + 1) + (n + 1)) % (n + 1);
  holder = idx == 0 ? PID_NONE : ps[idx - 1];
  seq++;
  stateChanged();
}

// ======================= History =======================
static void saveHistory() { prefs.putBytes("hist", &hist, sizeof(hist)); }

static const HistRec* histAt(int i) {  // 0 = most recent
  if (i < 0 || i >= hist.count) return nullptr;
  return &hist.recs[(hist.head - 1 - i + HIST_MAX * 2) % HIST_MAX];
}

static void recordHistory(uint8_t result, uint8_t winner) {
  HistRec& r = hist.recs[hist.head];
  memset(&r, 0, sizeof(r));
  r.gameNo = game.gameNo;
  r.result = result;
  r.youWon = (result == RES_WIN && winner == 0 && !isWatch()) ? 1 : 0;
  if (result == RES_WIN) {
    char nm[16];
    pidName(winner, nm, sizeof(nm));
    strncpy(r.winner, nm, NAME_LEN);
  }
  r.rounds    = (uint8_t)min((int)game.round, 255);
  uint8_t ps[MAX_PIDS];
  r.players   = (uint8_t)participants(ps, false);
  r.minutes   = (uint16_t)(gameClock() / 60000UL);
  r.finalLife = game.life;
  r.startLife = settings.startLife;
  logLife();
  int n = game.logN;
  if (n <= HIST_PTS) {
    for (int i = 0; i < n; i++) r.pts[i] = game.lifeLog[i];
    r.nPts = (uint8_t)n;
  } else {
    for (int j = 0; j < HIST_PTS; j++) r.pts[j] = game.lifeLog[j * (n - 1) / (HIST_PTS - 1)];
    r.nPts = HIST_PTS;
  }
  hist.head = (uint8_t)((hist.head + 1) % HIST_MAX);
  if (hist.count < HIST_MAX) hist.count++;
  if (!isWatch()) {
    hist.games++;
    if (r.youWon) hist.wins++;
  }
  histSel = 0;
  saveHistory();
}

// ======================= New game =======================
static void newGame(uint8_t startLife, uint32_t gid, uint16_t gameNo, bool broadcast,
                    uint8_t result = RES_NONE, uint8_t winner = PID_NONE) {
  Packet p;
  bool send = broadcast && usesRadio() && radioOn;
  if (send) {  // build before the slots are cleared, so the winner's address is still known
    p = makePacket(PKT_RESET);
    p.gameId    = gid;
    p.gameNo    = gameNo;
    p.startLife = startLife;
    p.result    = result;
    pidToMac(winner, p.winner);
  }
  settings.startLife = startLife;
  uint8_t keepOrder[NUM_SEATS];                 // seating usually stays the same between games
  memcpy(keepOrder, game.order, NUM_SEATS);
  uint8_t  keepN   = game.orderN;
  uint16_t keepSeq = game.orderSeq;
  memset(&game, 0, sizeof(game));
  memcpy(game.order, keepOrder, NUM_SEATS);
  game.orderN   = keepN;
  game.orderSeq = keepSeq;
  game.host     = broadcast || localOpps() ? 0 : PID_NONE;  // whoever starts the game sets the order
  for (int i = 0; i < MAX_OPP; i++) game.tLife[i] = startLife;
  game.ver     = GAME_VER;
  game.gameId  = gid;
  game.gameNo  = gameNo;
  game.life    = startLife;
  game.monarch = game.initiative = game.active = game.first = PID_NONE;
  elapsedBase  = millis();
  memset(live, 0, sizeof(live));
  memset(applied, 0, sizeof(applied));
  undoN = 0; undoPillUntil = 0; lastChangeAt = 0;
  cmdIdx = 0; cmdK = 0; atkMask = 0; atkAmt = 0; atkK = 0;
  tableSel = PID_NONE; tableEditPsn = false;
  deltaVal = 0; spinning = false; holdDir = 0;
  logLife();
  scheduleSetSave();
  stateChanged();
  if (send) sendPacket(p, 3);
}

static void confirmEndGame() {
  uint8_t ps[MAX_PIDS];
  int n = participants(ps, false);
  uint8_t result = RES_NONE, winner = PID_NONE;
  if (endSel < n) { result = RES_WIN; winner = ps[endSel]; }
  else if (endSel == n) result = RES_DRAW;
  if (result != RES_NONE) recordHistory(result, winner);
  newGame(settings.startLife, esp_random() | 1, (uint16_t)(game.gameNo + 1), true, result, winner);
  showToast(result == RES_WIN ? "Saved. New game" : result == RES_DRAW ? "Draw saved" : "New game", C_GOOD);
}

// ======================= Attacks =======================
static void applyTableAttack() {
  int n = oppCount();
  UndoEntry& e = undoEntry(true);
  e.seq = 0;
  int hit = 0;
  for (int i = 0; i < n; i++) {
    if (!(atkMask & (1 << i)) || tableOppDead(i)) continue;
    switch (atkType) {
      case AT_DMG:    game.tLife[i] -= atkAmt; e.dTLife[i] -= atkAmt; break;
      case AT_CMD: {
        int b = game.tCmd[i][atkK];
        game.tCmd[i][atkK] = (uint8_t)min(99, b + atkAmt);
        e.dTCmd[i][atkK] += game.tCmd[i][atkK] - b;
        game.tLife[i] -= atkAmt; e.dTLife[i] -= atkAmt;
        break;
      }
      case AT_INFECT: {
        int b = game.tPoison[i];
        game.tPoison[i] = (uint8_t)min(99, b + atkAmt);
        e.dTPoison[i] += game.tPoison[i] - b;
        break;
      }
      default:        game.tLife[i] += atkAmt; e.dTLife[i] += atkAmt; break;
    }
    hit++;
  }
  if (!hit) { undoN--; showToast("No living target", C_WARN); return; }
  int gain = (atkLifelink && atkType != AT_HEAL) ? atkAmt * hit : 0;
  int b = game.life;
  game.life = (int16_t)constrain(b + gain, -999, 999);
  e.dLife += game.life - b;
  char msg[32];
  if (gain) snprintf(msg, sizeof(msg), "Hit %d, +%d you", hit, gain);
  else snprintf(msg, sizeof(msg), "Hit %d", hit);
  showToast(msg, C_GOOD);
  atkAmt = 0;
  stateChanged();
}

static void sendAttack() {
  int n = oppCount();
  if (n == 0 || atkAmt <= 0) return;
  if (!(atkMask & ((1 << n) - 1))) { showToast("Pick a target", C_WARN); return; }
  if (isTable()) { applyTableAttack(); return; }
  if (!isPod() || !radioOn) return;
  uint32_t seq = esp_random() | 1;
  int sent = 0, skipped = 0;
  for (int i = 0; i < n; i++) {
    if (!(atkMask & (1 << i))) continue;
    if (!oppOnline(i)) { skipped++; continue; }
    Packet p = makePacket(PKT_ATTACK);
    memcpy(p.target, game.oppMac[i], 6);
    p.atype    = atkType;
    p.cmdIdx   = atkK;
    p.lifelink = (atkLifelink && atkType != AT_HEAL) ? 1 : 0;
    p.amount   = (int16_t)atkAmt;
    p.seq      = seq;
    sendPacket(p, 3);
    if (atkType == AT_HEAL) live[i].life += atkAmt;            // optimistic; their heartbeat confirms
    else if (atkType == AT_INFECT) live[i].poison += atkAmt;
    else live[i].life -= atkAmt;
    sent++;
  }
  if (!sent) { showToast("Target offline", C_WARN); return; }
  int gain = (atkLifelink && atkType != AT_HEAL) ? atkAmt * sent : 0;
  UndoEntry& e = undoEntry(true);
  e.seq   = seq;
  e.dLife = (int16_t)gain;
  game.life = (int16_t)constrain(game.life + gain, -999, 999);
  char msg[32];
  if (skipped) snprintf(msg, sizeof(msg), "Sent, %d offline", skipped);
  else if (gain) snprintf(msg, sizeof(msg), "Sent, +%d you", gain);
  else snprintf(msg, sizeof(msg), "Sent to %d", sent);
  showToast(msg, skipped ? C_WARN : C_GOOD);
  atkAmt = 0;
  stateChanged();
}

static void cycleAtkType() {
  if (atkType == AT_CMD && settings.partner && atkK == 0) { atkK = 1; return; }
  atkK = 0;
  atkType = (uint8_t)((atkType + 1) % NUM_AT);
}

static const char* atkLabel() {
  switch (atkType) {
    case AT_DMG:    return "Damage";
    case AT_CMD:    return settings.partner ? (atkK ? "Cmdr 2" : "Cmdr 1") : "Commander";
    case AT_INFECT: return "Infect";
    default:        return "Heal";
  }
}
static uint16_t atkColor() {
  switch (atkType) {
    case AT_DMG:    return C_BAD;
    case AT_CMD:    return C_WARN;
    case AT_INFECT: return C_POISON;
    default:        return C_HEAL;
  }
}

// ======================= Color picker =======================
static bool seatAvailable(uint8_t s) {
  if (!isPod()) return true;
  int n = oppCount();
  for (int i = 0; i < n; i++)
    if (oppOnline(i) && game.oppSeat[i] == s) return false;
  return true;
}

static void openColorPicker() {
  if (!isPod()) return;
  colorPicking = true;
  colorSel = settings.seat;
  for (int k = 0; k < NUM_SEATS && !seatAvailable((uint8_t)colorSel); k++) colorSel = (colorSel + 1) % NUM_SEATS;
  pickerOpen = false;
  endOpen = false;
  orderOpen = false;
  wantSend = true;   // tell the pod we're choosing, so our old color frees up
  dirty = true;
}

static void colorTurn(int d) {
  int dir = d > 0 ? 1 : -1;
  for (int k = 0; k < NUM_SEATS; k++) {
    colorSel = (colorSel + dir + NUM_SEATS) % NUM_SEATS;
    if (seatAvailable((uint8_t)colorSel)) break;
  }
  dirty = true;
}

static void colorConfirm() {
  if (!seatAvailable((uint8_t)colorSel)) { showToast("Taken, pick another", C_WARN); return; }
  settings.seat = (uint8_t)colorSel;
  colorPicking = false;
  scheduleSetSave();
  wantSend = true;
  char m[32];
  snprintf(m, sizeof(m), "You're %s", SEAT_NAMES[settings.seat]);
  showToast(m, SEAT_COLORS[settings.seat]);
}

// ======================= Turn order screen =======================
static bool canSetOrder() {
  if (isWatch()) return false;
  if (localOpps()) return true;
  return game.host == 0 || game.host == PID_NONE;
}

// Colors of the current players that haven't been placed yet
static int orderRemaining(uint8_t* out) {
  uint8_t ps[MAX_PIDS];
  int n = participants(ps, false), m = 0;
  for (int k = 0; k < n; k++) {
    uint8_t s = pidSeat(ps[k]);
    if (s >= NUM_SEATS) continue;
    bool used = false;
    for (int j = 0; j < orderPos; j++) if (orderPicked[j] == s) used = true;
    for (int j = 0; j < m; j++) if (out[j] == s) used = true;
    if (!used) out[m++] = s;
  }
  return m;
}

static uint8_t pidForSeat(uint8_t s) {
  uint8_t ps[MAX_PIDS];
  int n = participants(ps, false);
  for (int k = 0; k < n; k++) if (pidSeat(ps[k]) == s) return ps[k];
  return PID_NONE;
}

static void openOrder() {
  if (!canSetOrder()) {
    char nm[16], m[32];
    pidName(game.host, nm, sizeof(nm));
    snprintf(m, sizeof(m), "%s sets the order", nm);
    showToast(m, C_DIM);
    return;
  }
  orderPos  = 0;
  orderCand = 0;
  uint8_t rem[NUM_SEATS];
  if (orderRemaining(rem) < 2) { showToast("Need 2+ players", C_DIM); return; }
  orderOpen = true;
  dirty = true;
}

static void orderPlace() {
  uint8_t rem[NUM_SEATS];
  int m = orderRemaining(rem);
  if (m == 0) return;
  orderPicked[orderPos++] = rem[orderCand % m];
  orderCand = 0;
  if (m == 1) {  // that was the last one
    memcpy(game.order, orderPicked, NUM_SEATS);
    game.orderN = (uint8_t)orderPos;
    game.orderSeq++;
    game.host = 0;
    orderOpen = false;
    showToast("Turn order set", C_GOOD);
    stateChanged();
  }
  dirty = true;
}

// ======================= Packets in =======================
static bool newer(uint16_t in, uint16_t mine, const uint8_t* fromMac) {
  if (in > mine) return true;
  return in == mine && in != 0 && memcmp(fromMac, myMac, 6) > 0;  // tie: higher address wins
}

static void handleState(const uint8_t* mac, const Packet& p) {
  if (p.gameNo > game.gameNo) newGame(p.startLife, p.gameId, p.gameNo, false);  // we missed a reset
  else if (p.gameNo < game.gameNo) return;   // they're behind; they'll catch up from our heartbeat
  int s = findOrAssignSlot(mac);
  if (s < 0) return;
  uint8_t seat = p.seat < NUM_SEATS ? p.seat : 0xFF;  // 0xFF: they're still picking a color
  if (game.oppSeat[s] != seat || memcmp(game.oppName[s], p.name, NAME_LEN) != 0 ||
      game.oppPartner[s] != (p.partner ? 1 : 0)) {
    game.oppSeat[s] = seat;
    memcpy(game.oppName[s], p.name, NAME_LEN);
    game.oppName[s][NAME_LEN] = 0;
    game.oppPartner[s] = p.partner ? 1 : 0;
    scheduleGameSave();
  }
  live[s].life     = p.life;
  live[s].poison   = p.poison;
  live[s].dead     = p.dead;
  live[s].lastSeen = millis();
  live[s].seen     = true;
  // Two dials on one color: the one with the lower address picks again
  if (isPod() && !colorPicking && seat == settings.seat && memcmp(mac, myMac, 6) > 0) {
    openColorPicker();
    showToast("Taken, pick again", C_WARN);
  }
  if (game.host == PID_NONE && memcmp(p.host, ZERO_MAC, 6) != 0) game.host = macToPid(p.host);
  if (newer(p.orderSeq, game.orderSeq, mac)) {
    memcpy(game.order, p.order, NUM_SEATS);
    game.orderN   = (uint8_t)min((int)p.orderN, NUM_SEATS);
    game.orderSeq = p.orderSeq;
    scheduleGameSave();
  }
  if (newer(p.monarchSeq, game.monarchSeq, mac)) {
    game.monarch = macToPid(p.monarch);
    game.monarchSeq = p.monarchSeq;
    scheduleGameSave();
  }
  if (newer(p.initSeq, game.initSeq, mac)) {
    game.initiative = macToPid(p.initiative);
    game.initSeq = p.initSeq;
    scheduleGameSave();
  }
  if (newer(p.dnSeq, game.dnSeq, mac)) {
    game.dayNight = p.dayNight % 3;
    game.dnSeq = p.dnSeq;
    scheduleGameSave();
  }
  if (newer(p.turnSeq, game.turnSeq, mac)) {
    uint8_t a = macToPid(p.active);
    if (p.turnSeq != game.turnSeq || a != game.active) adoptTurn(a, macToPid(p.first), p.round, p.turnSeq);
  }
  dirty = true;
}

static void handleAttack(const uint8_t* mac, const Packet& p) {
  if (isWatch() || memcmp(p.target, myMac, 6) != 0) return;
  if (seqSeen(p.seq)) return;
  int s = findOrAssignSlot(mac);
  if (s < 0) return;
  int amt = constrain((int)p.amount, 1, 99);
  uint8_t k = p.cmdIdx & 1;
  switch (p.atype) {
    case AT_DMG:    game.life = (int16_t)(game.life - amt); break;
    case AT_CMD:    game.life = (int16_t)(game.life - amt);
                    game.cmd[s][k] = (uint8_t)min(99, game.cmd[s][k] + amt); break;
    case AT_INFECT: game.poison = (uint8_t)min(99, game.poison + amt); break;
    case AT_HEAL:   game.life = (int16_t)(game.life + amt); break;
    default: return;
  }
  Applied& a = applied[appliedPos];
  a.seq = p.seq; a.slot = (uint8_t)s; a.type = p.atype; a.k = k; a.amt = (int16_t)amt;
  appliedPos = (appliedPos + 1) % 16;
  char nm[16], msg[32];
  snprintf(nm, sizeof(nm), "%s", SEAT_NAMES[p.seat % NUM_SEATS]);
  if (p.name[0]) { memcpy(nm, p.name, NAME_LEN); nm[NAME_LEN] = 0; }
  switch (p.atype) {
    case AT_DMG:    snprintf(msg, sizeof(msg), p.lifelink ? "%s drained %d" : "%s hit you %d", nm, amt); break;
    case AT_CMD:    snprintf(msg, sizeof(msg), "%s cmdr: %d", nm, amt); break;
    case AT_INFECT: snprintf(msg, sizeof(msg), "%s: %d poison", nm, amt); break;
    default:        snprintf(msg, sizeof(msg), "%s healed you %d", nm, amt); break;
  }
  showToast(msg, p.atype == AT_HEAL ? C_HEAL : C_BAD);
  beep(1200, 120);
  lastActivity = millis();  // keeps us awake, never undims
  stateChanged();
}

static void handleUndo(const uint8_t* mac, const Packet& p) {
  if (isWatch()) return;
  int s = findOrAssignSlot(mac);
  for (int i = 0; i < 16; i++) {
    Applied& a = applied[i];
    if (!a.seq || a.seq != p.seq || a.slot != s) continue;
    switch (a.type) {
      case AT_DMG:    game.life = (int16_t)(game.life + a.amt); break;
      case AT_CMD:    game.life = (int16_t)(game.life + a.amt);
                      game.cmd[s][a.k] = (uint8_t)max(0, game.cmd[s][a.k] - a.amt); break;
      case AT_INFECT: game.poison = (uint8_t)max(0, game.poison - a.amt); break;
      case AT_HEAL:   game.life = (int16_t)(game.life - a.amt); break;
    }
    a.seq = 0;
    char nm[16], msg[32];
    oppName(s, nm, sizeof(nm));
    snprintf(msg, sizeof(msg), "%s undid it", nm);
    showToast(msg, C_TEXT);
    stateChanged();
  }
}

static void handleReset(const uint8_t* mac, const Packet& p) {
  if (p.gameNo <= game.gameNo) return;  // repeat, or older
  if (p.result != RES_NONE) recordHistory(p.result, p.result == RES_WIN ? macToPid(p.winner) : PID_NONE);
  newGame(p.startLife, p.gameId, p.gameNo, false);
  game.host = macToPid(mac);   // the dial that started this game sets the turn order
  lastActivity = millis();
  showToast("New game", C_GOOD);
}

static void processRx() {
  RxItem it;
  while (rxQ && xQueueReceive(rxQ, &it, 0) == pdTRUE) {
    if (!usesRadio() || it.p.pod != settings.pod) continue;  // other pods share the air; ignore them
    switch (it.p.type) {
      case PKT_STATE:  handleState(it.mac, it.p);  break;
      case PKT_ATTACK: handleAttack(it.mac, it.p); break;
      case PKT_UNDO:   handleUndo(it.mac, it.p);   break;
      case PKT_RESET:  handleReset(it.mac, it.p);  break;
      default: break;
    }
  }
}

// ======================= Persistence =======================
static void saveGame() {
  game.elapsedMs = gameClock();
  elapsedBase = millis();
  prefs.putBytes("game", &game, sizeof(game));
}
static void saveSettings() { prefs.putBytes("set", &settings, sizeof(settings)); }

static void loadAll() {
  prefs.begin("mtgdial", false);
  Settings s;
  if (prefs.getBytesLength("set") == sizeof(s)) {
    prefs.getBytes("set", &s, sizeof(s));
    if (s.ver == SETTINGS_VER) { settings = s; settings.name[NAME_LEN] = 0; }
  } else if (prefs.getBytesLength("set") == sizeof(SettingsV4)) {   // keep settings from 0.3.x
    SettingsV4 o;
    prefs.getBytes("set", &o, sizeof(o));
    if (o.ver == 4) {
      settings.startLife = o.startLife; settings.mode = o.mode; settings.seat = o.seat;
      settings.oppCount = o.oppCount; settings.sound = o.sound; settings.bright = o.bright;
      settings.idle = o.idle; settings.pod = o.pod; settings.partner = o.partner;
      settings.lifeView = o.lifeView; settings.turnLimit = o.turnLimit;
      memcpy(settings.name, o.name, sizeof(settings.name));
      settings.name[NAME_LEN] = 0;
      prefs.putBytes("set", &settings, sizeof(settings));
    }
  }
  if (prefs.isKey("wpass")) prefs.remove("wpass");   // 0.2/0.3 saved it; we no longer keep it
  memset(&hist, 0, sizeof(hist));
  hist.ver = HIST_VER;
  HistStore h;
  if (prefs.getBytesLength("hist") == sizeof(h)) {
    prefs.getBytes("hist", &h, sizeof(h));
    if (h.ver == HIST_VER) hist = h;
  }
  Game g;
  if (prefs.getBytesLength("game") == sizeof(g)) {
    prefs.getBytes("game", &g, sizeof(g));
    if (g.ver == GAME_VER) { game = g; elapsedBase = millis(); return; }
  }
  newGame(settings.startLife, esp_random() | 1, 1, false);
}

// ======================= Settings =======================
static bool settingVisible(int item) {
  switch (item) {
    case S_POD:     return usesRadio();
    case S_OPPS:    return localOpps();
    case S_SEAT:
    case S_NAME:
    case S_PARTNER:
    case S_VIEW:    return !isWatch();
    default:        return true;
  }
}

static const uint8_t SG_ITEMS[NUM_SG][6] = {
  {S_NAME, S_SEAT, S_PARTNER, 0xFF, 0xFF, 0xFF},
  {S_START, S_MODE, S_POD, S_OPPS, S_TURN, 0xFF},
  {S_VIEW, S_FONT, S_BG, S_BRIGHT, S_SOUND, S_IDLE},
  {S_WIFI, S_UPDATE, 0xFF, 0xFF, 0xFF, 0xFF},
};

static bool itemInGroup(int g, int item) {
  for (int i = 0; i < 6 && SG_ITEMS[g][i] != 0xFF; i++) if (SG_ITEMS[g][i] == item) return true;
  return false;
}

// Keep setItem pointing at a visible item of the settings page on screen.
static void ensureSetItem() {
  int g = pageArg();
  if (itemInGroup(g, setItem) && settingVisible(setItem)) return;
  for (int i = 0; i < 6 && SG_ITEMS[g][i] != 0xFF; i++)
    if (settingVisible(SG_ITEMS[g][i])) { setItem = SG_ITEMS[g][i]; return; }
}

static void nextSetting() {   // tap: next item on this settings page
  int g = pageArg(), cnt = 0, at = 0;
  while (cnt < 6 && SG_ITEMS[g][cnt] != 0xFF) { if (SG_ITEMS[g][cnt] == setItem) at = cnt; cnt++; }
  for (int k = 1; k <= cnt; k++) {
    int it = SG_ITEMS[g][(at + k) % cnt];
    if (settingVisible(it)) { setItem = it; return; }
  }
}

static void startNameEdit() {
  memset(nameBuf, ' ', NAME_LEN);
  nameBuf[NAME_LEN] = 0;
  memcpy(nameBuf, settings.name, strlen(settings.name));
  namePos = 0;
  nameEditing = true;
  dirty = true;
}

static void nameTurn(int d) {
  const int len = (int)sizeof(NAME_CHARS) - 1;
  int idx = 0;
  for (int i = 0; i < len; i++) if (NAME_CHARS[i] == nameBuf[namePos]) idx = i;
  idx = ((idx + d) % len + len) % len;
  nameBuf[namePos] = NAME_CHARS[idx];
  dirty = true;
}

static void finishNameEdit() {
  int end = NAME_LEN;
  while (end > 0 && nameBuf[end - 1] == ' ') end--;
  memset(settings.name, 0, sizeof(settings.name));
  memcpy(settings.name, nameBuf, end);
  nameEditing = false;
  scheduleSetSave();
  wantSend = true;
  dirty = true;
}

static void nameNext() {
  namePos++;
  if (namePos >= NAME_LEN) finishNameEdit();
  dirty = true;
}

static void applyMode(uint8_t mode) {
  if (mode == settings.mode) return;
  settings.mode = mode;
  if (usesRadio()) startRadio(); else stopRadio();
  cmdIdx = 0; cmdK = 0; atkMask = 0; tableSel = PID_NONE;
  PageRef r[MAX_SEC_PAGES];             // stay on Settings > Game, wherever it moved to
  int n = buildSection(SEC_SETTINGS, r);
  secIdx = SEC_SETTINGS;
  for (int i = 0; i < n; i++) if (r[i].arg == SG_GAME) pageIdx = i;
  secPage[SEC_SETTINGS] = pageIdx;
  ensureSetItem();
  if (isPod()) podChangedAt = millis();  // joining: color screen opens in a moment
}

static void adjustSetting(int d) {
  int s = d > 0 ? 1 : -1;
  switch (setItem) {
    case S_START: {
      static const uint8_t opts[3] = {20, 30, 40};
      int i = 0;
      for (int k = 0; k < 3; k++) if (opts[k] == settings.startLife) i = k;
      settings.startLife = opts[constrain(i + s, 0, 2)];
      break;
    }
    case S_MODE:    applyMode((uint8_t)constrain((int)settings.mode + s, 0, 3)); break;
    case S_POD:
      settings.pod = (uint8_t)(((settings.pod - 1 + d) % 99 + 99) % 99 + 1);
      memset(game.oppUsed, 0, sizeof(game.oppUsed));  // new pod, new opponents
      memset(live, 0, sizeof(live));
      podChangedAt = millis();                         // pick a color once you settle on a code
      break;
    case S_SEAT:
      if (isPod()) openColorPicker();                  // in a pod, only free colors
      else settings.seat = (uint8_t)((settings.seat + NUM_SEATS + (d % NUM_SEATS)) % NUM_SEATS);
      wantSend = true;
      break;
    case S_NAME:    if (!nameEditing) startNameEdit(); break;
    case S_PARTNER: settings.partner = d > 0 ? 1 : 0; wantSend = true; break;
    case S_OPPS:    settings.oppCount = (uint8_t)constrain(settings.oppCount + d, 1, MAX_OPP); break;
    case S_VIEW:    settings.lifeView = d > 0 ? 1 : 0; break;
    case S_FONT:    settings.font = nextFont(settings.font, s); break;
    case S_TURN:    settings.turnLimit = (uint8_t)constrain((int)settings.turnLimit + s, 0, 5); break;
    case S_SOUND:   settings.sound = d > 0 ? 1 : 0; break;
    case S_BRIGHT:
      settings.bright = (uint8_t)constrain((int)settings.bright + d * 16, 16, 255);
      hw::setBrightness(settings.bright);
      break;
    case S_IDLE:    settings.idle = (uint8_t)constrain((int)settings.idle + s, 0, 3); break;
    case S_BG: {   // None, then each slot that holds an image
      int n = assets::numBgs, cur = assets::bg(bgSel) ? bgSel : -1;
      for (int step = 0; step <= n; step++) {
        cur += s;
        if (cur < -1) cur = n - 1;
        if (cur >= n) cur = -1;
        if (cur == -1 || assets::bg(cur)) break;
      }
      bgSel = (int8_t)cur;
      prefs.putChar("bg", bgSel);
      dirty = true;
      return;
    }
    case S_WIFI:    netRequest = NET_SETUP; return;
    case S_UPDATE:  setupForUpdate = true; netRequest = NET_SETUP; return;   // password is typed on the page
  }
  scheduleSetSave();
  dirty = true;
}

// ======================= Input per page =======================
static void atkDotPos(int i, int n, int& x, int& y) {
  float a = n <= 1 ? 270.0f : 220.0f + 100.0f * i / (n - 1);
  float r = a * (float)PI / 180.0f;
  x = 120 + (int)(86.0f * cosf(r));
  y = 120 + (int)(86.0f * sinf(r));
}

// Table page rows (shared by drawing and tapping)
static const int TABLE_ROW_H = 22;
static int tableRowY0(int rows) { return 122 - (rows - 1) * TABLE_ROW_H / 2; }

static void handleRotate(int d) {
  switch (currentPage()) {
    case P_LIFE:   changeLife(d); break;
    case P_CMD: {
      int n = oppCount();
      if (n == 0) break;
      if (cmdIdx >= n) cmdIdx = 0;
      changeCmd(cmdIdx, cmdK, d);
      break;
    }
    case P_ATTACK: atkAmt = constrain(atkAmt + d, 0, 99); dirty = true; break;
    case P_POISON: changePoison(d); break;
    case P_COUNTER: changeCtr(pageArg(), d); break;
    case P_SHARED:
      if (sharedSel == SH_MONARCH) cycleHolder(game.monarch, game.monarchSeq, d > 0 ? 1 : -1);
      else if (sharedSel == SH_INIT) cycleHolder(game.initiative, game.initSeq, d > 0 ? 1 : -1);
      else { game.dayNight = (uint8_t)((game.dayNight + (d > 0 ? 1 : 2)) % 3); game.dnSeq++; stateChanged(); }
      break;
    case P_TABLE:
      if (!isTable()) break;
      if (tableSel == PID_NONE) { showToast("Tap a player first", C_DIM); break; }
      if (tableSel == 0) { if (tableEditPsn) changePoison(d); else changeLife(d); }
      else if (tableEditPsn) changeTPoison(tableSel - 1, d);
      else changeTLife(tableSel - 1, d);
      break;
    case P_HISTORY:
      if (hist.count) histSel = constrain(histSel + (d > 0 ? 1 : -1), 0, hist.count - 1);
      dirty = true;
      break;
    case P_SETTINGS:
      if (nameEditing) nameTurn(d);
      else { ensureSetItem(); adjustSetting(d); }
      break;
    default: break;
  }
}

static void handleTap(int x, int y) {
  Page pg = currentPage();
  if (undoPillShowing() && y >= ZONE_BOTTOM && x > 60 && x < 180) { undoLast(); return; }
  switch (pg) {
    case P_CMD: {
      int n = oppCount();
      if (n == 0) break;
      if (y < ZONE_TOP + 10 && oppHasPartner(cmdIdx)) cmdK ^= 1;   // tap the name: other commander
      else { cmdIdx = (cmdIdx + 1) % n; cmdK = 0; }
      break;
    }
    case P_ATTACK: {
      int n = oppCount();
      if (n == 0) break;
      for (int i = 0; i < n; i++) {
        int dx, dy;
        atkDotPos(i, n, dx, dy);
        if (abs(x - dx) <= 18 && abs(y - dy) <= 18) { atkMask ^= (uint8_t)(1 << i); return; }
      }
      if (y >= ZONE_BOTTOM) {
        if (x < 120) cycleAtkType();
        else if (atkType != AT_HEAL) atkLifelink = !atkLifelink;
      } else if (y > ZONE_TOP - 10) {
        sendAttack();
      }
      break;
    }
    case P_SHARED:
      if (y < ZONE_TOP) sharedSel = (sharedSel + NUM_SHARED - 1) % NUM_SHARED;
      else if (y >= ZONE_BOTTOM - 20) sharedSel = (sharedSel + 1) % NUM_SHARED;
      break;
    case P_TABLE: {
      if (!isTable()) break;
      uint8_t ps[MAX_PIDS];
      int rows = participants(ps, false);
      int y0 = tableRowY0(rows);
      int r = (y - y0 + TABLE_ROW_H / 2) / TABLE_ROW_H;
      if (y < y0 - TABLE_ROW_H / 2 || r < 0 || r >= rows) break;
      if (tableSel == ps[r]) tableEditPsn = !tableEditPsn;   // tap again: switch life / poison
      else { tableSel = ps[r]; tableEditPsn = false; }
      break;
    }
    case P_TURN:
      if (spinning || isWatch()) break;
      if (y < ZONE_TOP) { openOrder(); break; }              // top: set turn order (host)
      if (game.round == 0 || game.active == PID_NONE) startSpin();
      else if (canPassTurn()) passTurn();
      else showToast("Not your turn", C_DIM);
      break;
    case P_SETTINGS:
      if (nameEditing) nameNext();
      else { ensureSetItem(); nextSetting(); }
      break;
    default: break;
  }
}

// ======================= Drawing =======================
static const int CX = 120, CY = 120;

// Text must stay inside the ring, and the screen is round: there is much less room near
// the top and bottom. fitText() picks the largest font up to `f` that fits at that height
// (and within maxW), and shrinks the smallest one if even that is too wide.
static const lgfx::IFont* smallerFont(const lgfx::IFont* f) {
  if (f == &fonts::FreeSansBold18pt7b) return &fonts::FreeSansBold12pt7b;
  if (f == &fonts::FreeSansBold12pt7b) return &fonts::FreeSansBold9pt7b;
  return nullptr;
}
static int textRoom(int x, int y, const lgfx::IFont* f, float size) {
  const int r = 109;   // just inside the ring
  int half = f == &fonts::Font7 ? (int)(23 * size) : f == &fonts::FreeSansBold18pt7b ? 14
           : f == &fonts::FreeSansBold12pt7b ? 10 : 7;
  int dy = abs(y - CY) + half;
  if (dy >= r) return 0;
  return 2 * ((int)sqrtf((float)(r * r - dy * dy)) - abs(x - CX));
}
template <class G>
static void setStyled(G& g, const lgfx::IFont* f, float size) {
  const lgfx::IFont* s = styled(f, size);
  g.setFont(s);
  g.setTextSize(size);
}
template <class G>
static void fitText(G& g, const char* s, int x, int y, const lgfx::IFont* f, float size = 1.0f, int maxW = 240) {
  setStyled(g, f, size);
  if (f == &fonts::Font7 && !fontpack::active()) return;   // classic big digits: placed by hand
  int w = g.textWidth(s), room = min(maxW, textRoom(x, y, f, size));
  while (w > room) {
    const lgfx::IFont* sm = smallerFont(f);
    if (!sm) {
      if (room > 0) setStyled(g, f, size * room / w);
      return;
    }
    f = sm;
    setStyled(g, f, size);
    w = g.textWidth(s);
    room = min(maxW, textRoom(x, y, f, size));
  }
}

static void txt(const char* s, int x, int y, const lgfx::IFont* f, uint16_t c,
                float size = 1.0f, textdatum_t datum = textdatum_t::middle_center, int maxW = 240) {
  if (datum == textdatum_t::middle_center) {
    fitText(canvas, s, x, y, f, size, maxW);
  } else {
    setStyled(canvas, f, size);
  }
  canvas.setTextColor(c);
  canvas.setTextDatum(datum);
  canvas.drawString(s, x, y);
}
// Same, for a line with an arrow on each side
static void txtArrows(const char* s, int y, const lgfx::IFont* f, uint16_t c) {
  txt(s, CX, y, f, c, 1.0f, textdatum_t::middle_center, 164);
}

static void ring(uint16_t c) {
  canvas.fillArc(CX, CY, 119, 111, 0.0f, 360.0f, c);   // arc, not a filled disc: backgrounds show through
}

// Arc that starts at 12 o'clock and runs clockwise for `frac` of a full turn
static void arcFrom12(int r0, int r1, float frac, uint16_t c) {
  if (frac <= 0) return;
  if (frac > 1) frac = 1;
  float end = 270.0f + 360.0f * frac;
  if (end <= 360.0f) canvas.fillArc(CX, CY, r0, r1, 270.0f, end, c);
  else {
    canvas.fillArc(CX, CY, r0, r1, 270.0f, 360.0f, c);
    canvas.fillArc(CX, CY, r0, r1, 0.0f, end - 360.0f, c);
  }
}

static void drawDelta(Page pg, int y, bool positiveIsGood) {
  if (!deltaVal || deltaPage != pg) return;
  char b[12];
  snprintf(b, sizeof(b), "%+d", deltaVal);
  bool good = (deltaVal > 0) == positiveIsGood;
  txt(b, CX, y, &fonts::FreeSansBold12pt7b, good ? C_GOOD : C_BAD);
}

static void drawDots(int n, int active) {
  if (n > 6) {   // too many for a straight row: follow the inside of the ring
    const float step = 0.08f;   // radians
    for (int i = 0; i < n; i++) {
      float a = (i - (n - 1) / 2.0f) * step;
      int x = CX + (int)lroundf(103.0f * sinf(a)), y = CY + (int)lroundf(103.0f * cosf(a));
      if (i == active) canvas.fillCircle(x, y, 3, C_TEXT);
      else canvas.drawCircle(x, y, 2, C_DIM);
    }
    return;
  }
  int x0 = CX - (n - 1) * 6;
  for (int i = 0; i < n; i++) {
    if (i == active) canvas.fillCircle(x0 + i * 12, 222, 4, C_TEXT);
    else canvas.drawCircle(x0 + i * 12, 222, 3, C_DIM);
  }
}

static void drawUndoPill() {
  if (!undoPillShowing()) return;
  canvas.fillRoundRect(78, 182, 84, 24, 12, C_BG);
  canvas.drawRoundRect(78, 182, 84, 24, 12, C_TEXT);
  txt("Undo", CX, 194, &fonts::FreeSansBold9pt7b, C_TEXT);
}

// ---- Life-page status: shared tokens up top, your counters as pills along the bottom
static void iconCrown(int x, int y, uint16_t c) {
  canvas.fillRect(x - 7, y + 1, 15, 4, c);
  canvas.fillTriangle(x - 7, y + 1, x - 7, y - 6, x - 2, y + 1, c);
  canvas.fillTriangle(x - 4, y + 1, x, y - 7, x + 4, y + 1, c);
  canvas.fillTriangle(x + 2, y + 1, x + 7, y - 6, x + 7, y + 1, c);
}
static void iconSun(int x, int y, uint16_t c) {
  canvas.fillCircle(x, y, 4, c);
  for (int a = 0; a < 8; a++) {
    float r = a * 0.785398f;
    canvas.drawLine(x + (int)(6 * cosf(r)), y + (int)(6 * sinf(r)), x + (int)(8 * cosf(r)), y + (int)(8 * sinf(r)), c);
  }
}
static void iconMoon(int x, int y, uint16_t c, uint16_t bg) {
  canvas.fillCircle(x, y, 7, c);
  canvas.fillCircle(x + 4, y - 3, 6, bg);
}
static void iconCastle(int x, int y, uint16_t c) {
  canvas.fillRect(x - 6, y - 2, 13, 8, c);
  for (int i = -6; i <= 4; i += 5) canvas.fillRect(x + i, y - 6, 3, 4, c);
  canvas.fillRect(x - 1, y + 2, 3, 4, C_BG);
}
static void iconInitiative(int x, int y, uint16_t c) {   // a dungeon doorway
  canvas.fillRect(x - 6, y - 2, 13, 9, c);
  canvas.fillCircle(x, y - 2, 6, c);
  canvas.fillRect(x - 3, y - 1, 7, 8, C_BG);
  canvas.fillCircle(x, y - 1, 3, C_BG);
}

// A user icon (20x20, big-endian RGB565, 0xF81F = see-through), centered on x,y
static bool drawUserIcon(int slot, int x, int y) {
  const uint8_t* p = assets::icon(slot);
  if (!p) return false;
  const int n = assets::ICON_PX, x0 = x - n / 2, y0 = y - n / 2;
  for (int r = 0; r < n; r++)
    for (int c = 0; c < n; c++, p += 2) {
      uint16_t v = (uint16_t)(p[0] << 8 | p[1]);
      if (v != assets::TRANSPARENT) canvas.drawPixel(x0 + c, y0 + r, v);
    }
  return true;
}

static void drawStatus() {
  // Top: monarch, initiative, day/night, city's blessing (only what's active)
  static const int16_t slotX[4] = {82, 158, 58, 182}, slotY[4] = {50, 50, 68, 68};
  int k = 0;
  auto badge = [&](uint16_t ringC) -> int {
    int x = slotX[k], y = slotY[k];
    canvas.fillCircle(x, y, 11, C_BG);
    canvas.drawCircle(x, y, 11, ringC);
    k++;
    return k - 1;
  };
  if (game.monarch != PID_NONE) {
    uint16_t c = game.monarch == 0 ? C_GOLD : pidColor(game.monarch);
    int i = badge(c); if (!drawUserIcon(assets::IC_MONARCH, slotX[i], slotY[i])) iconCrown(slotX[i], slotY[i] + 1, c);
  }
  if (game.initiative != PID_NONE) {
    uint16_t c = game.initiative == 0 ? SHARED_COLORS[SH_INIT] : pidColor(game.initiative);
    int i = badge(c); if (!drawUserIcon(assets::IC_INIT, slotX[i], slotY[i])) iconInitiative(slotX[i], slotY[i], c);
  }
  if (game.dayNight % 3) {
    uint16_t c = SHARED_COLORS[SH_DAYNIGHT];
    int i = badge(c);
    if (game.dayNight % 3 == 1) { if (!drawUserIcon(assets::IC_DAY, slotX[i], slotY[i])) iconSun(slotX[i], slotY[i], C_GOLD); }
    else if (!drawUserIcon(assets::IC_NIGHT, slotX[i], slotY[i])) iconMoon(slotX[i], slotY[i], c, C_BG);
  }
  if (game.ctr[CT_BLESS] && k < 4) {
    uint16_t c = CTRS[CT_BLESS].color;
    int i = badge(c); if (!drawUserIcon(assets::IC_BLESS, slotX[i], slotY[i])) iconCastle(slotX[i], slotY[i], c);
  }

  // Bottom: poison, worst commander damage, then every counter above zero
  struct Pill { char t[10]; uint16_t c; int8_t icon; };   // icon: user icon slot replacing the letter
  Pill pills[NUM_PCTR + 2];
  int np = 0;
  int maxCmd = 0, n = oppCount();
  for (int i = 0; i < n; i++) maxCmd = max(maxCmd, (int)max(game.cmd[i][0], game.cmd[i][1]));
  auto addPill = [&](const char* tag, int value, uint16_t c, int iconSlot) {
    bool ic = assets::icon(iconSlot) != nullptr;
    if (ic) snprintf(pills[np].t, sizeof(pills[np].t), "%d", value);
    else    snprintf(pills[np].t, sizeof(pills[np].t), "%s%d", tag, value);
    pills[np].c = c;
    pills[np++].icon = ic ? (int8_t)iconSlot : -1;
  };
  if (game.poison) addPill("P", game.poison, game.poison >= 7 ? C_WARN : C_POISON, assets::IC_POISON);
  if (maxCmd)      addPill("C", maxCmd, maxCmd >= 15 ? C_WARN : C_TEXT, assets::IC_CMD);
  for (int c = 0; c < NUM_PCTR; c++) {
    if (game.ctr[c] <= 0 || (CTRS[c].flags & CF_FLAG)) continue;
    int v = (CTRS[c].flags & CF_TAX) ? game.ctr[c] * 2 : game.ctr[c];
    addPill(CTRS[c].tag, v, CTRS[c].color, CTRS[c].icon);
  }
  if (!np) return;
  setStyled(canvas, &fonts::FreeSansBold9pt7b, 1.0f);
  const int gap = 4, padX = 6, maxW = settings.lifeView == 1 ? 124 : 150;
  int w[NUM_PCTR + 2], total = 0, shown = 0;
  for (int i = 0; i < np; i++) {
    w[i] = canvas.textWidth(pills[i].t) + padX * 2 + (pills[i].icon >= 0 ? assets::ICON_PX + 2 : 0);
    int extra = (i < np - 1) ? 26 : 0;   // keep room for a "+n" pill if more follow
    if (total + w[i] + (shown ? gap : 0) + extra > maxW && i < np - 1) break;
    total += w[i] + (shown ? gap : 0);
    shown++;
  }
  char more[6] = "";
  int moreW = 0;
  if (shown < np) {
    snprintf(more, sizeof(more), "+%d", np - shown);
    moreW = canvas.textWidth(more) + padX * 2;
    total += gap + moreW;
  }
  int x = CX - total / 2;
  const int y = 190, h = 20;
  for (int i = 0; i < shown; i++) {
    canvas.fillRoundRect(x, y - h / 2, w[i], h, h / 2, C_BG);
    canvas.drawRoundRect(x, y - h / 2, w[i], h, h / 2, pills[i].c);
    if (pills[i].icon >= 0) {
      drawUserIcon(pills[i].icon, x + padX + assets::ICON_PX / 2 - 2, y);
      int tx = x + padX + assets::ICON_PX;
      txt(pills[i].t, tx + (w[i] - (tx - x)) / 2 - 2, y + 1, &fonts::FreeSansBold9pt7b, pills[i].c);
    } else {
      txt(pills[i].t, x + w[i] / 2, y + 1, &fonts::FreeSansBold9pt7b, pills[i].c);
    }
    x += w[i] + gap;
  }
  if (moreW) {
    canvas.drawRoundRect(x, y - h / 2, moreW, h, h / 2, C_DIM);
    txt(more, x + moreW / 2, y + 1, &fonts::FreeSansBold9pt7b, C_DIM);
  }
}

#if HW_HAS_BATTERY
// Small battery beside the page title: filled to the charge, or a bolt on USB
static void drawBattery(int x, int y) {
  int p = hw::batteryPct();
  uint16_t c = p < 0 ? C_GOOD : p <= 10 ? C_BAD : p <= 25 ? C_WARN : C_DIM;
  canvas.drawRoundRect(x, y - 5, 18, 10, 2, c);
  canvas.fillRect(x + 18, y - 2, 2, 4, c);
  if (p < 0) {
    canvas.fillTriangle(x + 10, y - 4, x + 5, y + 1, x + 9, y + 1, c);
    canvas.fillTriangle(x + 8, y + 3, x + 13, y - 1, x + 9, y - 1, c);
  } else {
    canvas.fillRect(x + 2, y - 3, max(1, 14 * p / 100), 6, c);
  }
}
#endif

static void drawLife() {
  bool dead = isDead();
  uint16_t sc = dead ? C_DIM : SEAT_COLORS[settings.seat];
  if (settings.lifeView == 1) {
    // Ring empties as life drops; gold inner arc shows life above the starting total
    canvas.fillArc(CX, CY, 119, 110, 0.0f, 360.0f, C_TRACK);
    arcFrom12(119, 110, (float)game.life / settings.startLife, sc);
    if (game.life > settings.startLife)
      arcFrom12(106, 102, (float)(game.life - settings.startLife) / settings.startLife, C_GOLD);
  } else {
    ring(sc);
  }
  txt("LIFE", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
#if HW_HAS_BATTERY
  drawBattery(143, 33);
#endif
  drawDelta(P_LIFE, 60, true);
  char b[24];
  snprintf(b, sizeof(b), "%d", game.life);
  txt(b, CX, 128, &fonts::Font7, dead ? C_BAD : C_TEXT, 2.0f);
  if (dead) { txt("ELIMINATED", CX, 194, &fonts::FreeSansBold9pt7b, C_BAD); return; }
  drawStatus();
}

static void drawCmd() {
  int n = oppCount();
  if (n == 0) {
    ring(C_DIM);
    txt("CMD DAMAGE", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
    txt("No other dials", CX, 110, &fonts::FreeSansBold12pt7b, C_TEXT);
    txt("found yet", CX, 136, &fonts::FreeSansBold12pt7b, C_TEXT);
    return;
  }
  if (cmdIdx >= n) cmdIdx = 0;
  if (!oppHasPartner(cmdIdx)) cmdK = 0;
  uint16_t oc = oppColor(cmdIdx);
  ring(oc);
  txt("CMD FROM", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  char name[24];
  oppName(cmdIdx, name, sizeof(name));
  if (usesRadio() && !oppOnline(cmdIdx)) strncat(name, " (off)", sizeof(name) - strlen(name) - 1);
  txt(name, CX, 58, &fonts::FreeSansBold12pt7b, oc);
  bool partner = oppHasPartner(cmdIdx);
  if (partner) txt(cmdK ? "Commander 2" : "Commander 1", CX, 80, &fonts::FreeSans9pt7b, C_DIM);
  int v = game.cmd[cmdIdx][cmdK];
  char b[8];
  snprintf(b, sizeof(b), "%d", v);
  txt(b, CX, 126, &fonts::Font7, v >= CMD_LETHAL ? C_BAD : (v >= 15 ? C_WARN : C_TEXT), 1.5f);
  char foot[24];
  snprintf(foot, sizeof(foot), "Life %d", game.life);
  txt(foot, CX, 172, &fonts::FreeSansBold9pt7b, isDead() ? C_BAD : C_DIM);
  txt(partner ? "tap name: swap" : (n > 1 ? "tap: next" : ""), CX, 196, &fonts::FreeSans9pt7b, C_DIM);
}

static void drawAttack() {
  int n = oppCount();
  ring(atkColor());
  if (n == 0) {
    txt("ATTACK", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
    txt("No other dials", CX, 110, &fonts::FreeSansBold12pt7b, C_TEXT);
    txt("found yet", CX, 136, &fonts::FreeSansBold12pt7b, C_TEXT);
    return;
  }
  // Targets along the top arc: filled = selected
  for (int i = 0; i < n; i++) {
    int x, y;
    atkDotPos(i, n, x, y);
    uint16_t c = oppColor(i);
    bool sel = atkMask & (1 << i);
    bool on = oppOnline(i);
    if (sel) {
      canvas.fillCircle(x, y, 12, on ? c : C_DIM);
      canvas.drawCircle(x, y, 14, C_TEXT);
    } else {
      canvas.drawCircle(x, y, 12, on ? c : C_DIM);
    }
    char nm[16], ini[2] = {0, 0};
    oppName(i, nm, sizeof(nm));
    ini[0] = nm[0];
    txt(ini, x, y + 1, &fonts::FreeSansBold9pt7b, sel ? C_BG : (on ? c : C_DIM));
  }
  char b[8];
  snprintf(b, sizeof(b), "%d", atkAmt);
  txt(b, CX, 122, &fonts::Font7, atkAmt ? atkColor() : C_DIM, 1.5f);
  txt(atkAmt ? (atkMask ? "tap: send" : "tap a target") : "turn: amount", CX, 170, &fonts::FreeSans9pt7b, C_DIM);
  txt(atkLabel(), 84, 194, &fonts::FreeSansBold9pt7b, atkColor());
  if (atkType != AT_HEAL)
    txt(atkLifelink ? "LL on" : "LL off", 158, 194, &fonts::FreeSansBold9pt7b, atkLifelink ? C_GOOD : C_DIM);
}

static void drawPoison() {
  bool lethal = game.poison >= POISON_LETHAL;
  ring(lethal ? C_BAD : C_POISON);
  txt("POISON", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  drawDelta(P_POISON, 60, false);
  char b[8];
  snprintf(b, sizeof(b), "%d", game.poison);
  txt(b, CX, 128, &fonts::Font7, lethal ? C_BAD : C_TEXT, 2.0f);
  txt(lethal ? "ELIMINATED" : "/ 10", CX, 194, &fonts::FreeSansBold9pt7b, lethal ? C_BAD : C_DIM);
}

static void drawCounter(int c) {
  const CtrDef& d = CTRS[c];
  ring(d.color);
  txt("COUNTERS", CX, 32, &fonts::FreeSansBold9pt7b, C_DIM);
  drawUserIcon(d.icon, CX, 60);
  txt(d.name, CX, 86, &fonts::FreeSansBold12pt7b, d.color);
  char v[24];
  int val = game.ctr[c];
  if (d.flags & CF_FLAG) {
    txt(val ? "Yes" : "No", CX, 134, &fonts::FreeSansBold18pt7b, val ? d.color : C_DIM);
    return;
  }
  snprintf(v, sizeof(v), "%d", val);
  txt(v, CX, 136, &fonts::Font7, val ? C_TEXT : C_DIM, 1.2f);
  if (d.flags & CF_TAX) snprintf(v, sizeof(v), "casts  -  tax +%d", val * 2);
  else if (d.flags & CF_TURN) snprintf(v, sizeof(v), "resets each turn");
  else if (d.max < 99) snprintf(v, sizeof(v), "max %d", d.max);
  else v[0] = 0;
  if (v[0]) txt(v, CX, 190, &fonts::FreeSans9pt7b, C_DIM);
}

static void drawShared() {
  int c = sharedSel;
  uint16_t col = SHARED_COLORS[c];
  ring(col);
  txt("SHARED", CX, 32, &fonts::FreeSansBold9pt7b, C_DIM);
  txt(SHARED_NAMES[(c + NUM_SHARED - 1) % NUM_SHARED], CX, 58, &fonts::FreeSans9pt7b, C_DIM);
  canvas.fillTriangle(CX - 6, 74, CX + 6, 74, CX, 68, C_DIM);
  txt(SHARED_NAMES[c], CX, 92, &fonts::FreeSansBold12pt7b, col);
  char v[20];
  if (c == SH_MONARCH || c == SH_INIT) {
    uint8_t h = c == SH_MONARCH ? game.monarch : game.initiative;
    pidName(h, v, sizeof(v));
    txt(v, CX, 134, &fonts::FreeSansBold18pt7b, h == PID_NONE ? C_DIM : pidColor(h));
  } else {
    static const char* dn[3] = {"Neither", "Day", "Night"};
    txt(dn[game.dayNight % 3], CX, 134, &fonts::FreeSansBold18pt7b, game.dayNight ? col : C_DIM);
  }
  canvas.fillTriangle(CX - 6, 164, CX + 6, 164, CX, 170, C_DIM);
  txt(SHARED_NAMES[(c + 1) % NUM_SHARED], CX, 184, &fonts::FreeSans9pt7b, C_DIM);
}

static void drawTurn() {
  if (spinning) {
    uint8_t ps[MAX_PIDS];
    int n = participants(ps, true);
    uint8_t pid = n ? ps[spinShow % n] : PID_NONE;
    ring(pidColor(pid));
    txt("WHO'S FIRST?", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
    char nm[16];
    pidName(pid, nm, sizeof(nm));
    txt(nm, CX, 118, &fonts::FreeSansBold18pt7b, pidColor(pid));
    return;
  }
  if (game.round == 0 || game.active == PID_NONE) {
    ring(C_DIM);
    txt("TURNS", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
    txt("No turns yet", CX, 104, &fonts::FreeSansBold12pt7b, C_TEXT);
    txt(isWatch() ? "Waiting for players" : "tap: pick first player", CX, 140, &fonts::FreeSans9pt7b, C_DIM);
    if (canSetOrder()) txt(game.orderN ? "tap top: change order" : "tap top: set turn order", CX, 66, &fonts::FreeSans9pt7b, C_GOLD);
    // current order as colored dots
    uint8_t ps[MAX_PIDS];
    int n = participants(ps, false);
    int x0 = CX - (n - 1) * 9;
    for (int k = 0; k < n; k++) canvas.fillCircle(x0 + k * 18, 172, 6, pidColor(ps[k]));
    return;
  }
  uint8_t a = game.active;
  ring(pidColor(a));
  char b[32];
  snprintf(b, sizeof(b), "ROUND %u", (unsigned)game.round);
  txt(b, CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  char nm[16];
  pidName(a, nm, sizeof(nm));
  txt(nm, CX, 62, &fonts::FreeSansBold12pt7b, pidColor(a));
  uint32_t clk = gameClock();
  uint32_t turnMs = clk - game.turnStartMs;
  uint32_t lim = (uint32_t)TURN_LIMITS[settings.turnLimit] * 60000UL;
  uint16_t tc = C_TEXT;
  if (lim) {
    if (turnMs >= lim) { fmtMs(turnMs - lim, b, sizeof(b)); tc = C_BAD; }
    else { fmtMs(lim - turnMs, b, sizeof(b)); if (lim - turnMs < 10000UL) tc = C_WARN; }
  } else {
    fmtMs(turnMs, b, sizeof(b));
  }
  txt(b, CX, 108, &fonts::Font7, tc, 1.1f);
  char t2[24], line[40];
  fmtMs(clk, t2, sizeof(t2));
  snprintf(line, sizeof(line), "Game %s", t2);
  txt(line, CX, 148, &fonts::FreeSans9pt7b, C_DIM);
  if (!isWatch()) {
    uint32_t mine = game.totalMs[0] + (a == 0 ? turnMs : 0);
    fmtMs(mine, t2, sizeof(t2));
    snprintf(line, sizeof(line), "Your time %s", t2);
    txt(line, CX, 168, &fonts::FreeSans9pt7b, C_DIM);
  }
  if (canPassTurn()) txt("tap: end turn", CX, 196, &fonts::FreeSansBold9pt7b, C_GOOD);
}

static void drawTable() {
  ring(isWatch() ? C_DIM : SEAT_COLORS[settings.seat]);
  char t[24];
  if (isTable()) snprintf(t, sizeof(t), "TABLE");
  else snprintf(t, sizeof(t), "POD %u%s", (unsigned)settings.pod, isWatch() ? "  WATCHING" : "");
  txt(t, CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  uint8_t ps[MAX_PIDS];
  int rows = participants(ps, false);
  if (rows == 0) { txt("waiting for dials...", CX, 120, &fonts::FreeSans9pt7b, C_DIM); return; }
  const int rowH = TABLE_ROW_H;
  int y0 = tableRowY0(rows);
  char b[16];
  for (int r = 0; r < rows; r++) {
    uint8_t pid = ps[r];
    int y = y0 + r * rowH;
    bool dead = pidDead(pid);
    bool on = pid == 0 || oppOnline(pid - 1);
    int lifeV, psnV;
    if (pid == 0)       { lifeV = game.life;            psnV = game.poison; }
    else if (isTable()) { lifeV = game.tLife[pid - 1];  psnV = game.tPoison[pid - 1]; }
    else { lifeV = live[pid - 1].seen ? live[pid - 1].life : settings.startLife; psnV = live[pid - 1].poison; }
    uint16_t col = (dead || !on) ? C_DIM : C_TEXT;
    bool sel = isTable() && tableSel == pid;
    if (sel) canvas.drawRoundRect(32, y - 10, 160, 21, 6, tableEditPsn ? C_POISON : C_TEXT);
    if (game.round && game.active == pid) canvas.fillTriangle(38, y - 5, 38, y + 5, 45, y, C_GOOD);
    if (game.monarch == pid)    canvas.drawCircle(58, y, 9, C_GOLD);
    if (game.initiative == pid) canvas.drawCircle(58, y, 11, rgb(250, 140, 60));
    canvas.fillCircle(58, y, 6, pidColor(pid));
    pidName(pid, b, sizeof(b));
    txt(b, 72, y, &fonts::FreeSansBold9pt7b, col, 1.0f, textdatum_t::middle_left);
    if (sel && tableEditPsn) {
      snprintf(b, sizeof(b), "%dp", psnV);
      txt(b, 184, y, &fonts::FreeSansBold12pt7b, C_POISON, 1.0f, textdatum_t::middle_right);
      continue;
    }
    if (dead) snprintf(b, sizeof(b), "X");
    else snprintf(b, sizeof(b), "%d", lifeV);
    txt(b, 184, y, &fonts::FreeSansBold12pt7b, dead ? C_BAD : col, 1.0f, textdatum_t::middle_right);
    if (psnV > 0 && !dead) {  // small poison count beside life
      snprintf(b, sizeof(b), "%d", psnV);
      txt(b, 196, y, &fonts::FreeSans9pt7b, C_POISON, 1.0f, textdatum_t::middle_left);
    }
  }
  if (isTable() && tableSel == PID_NONE && rows < 6)
    txt("tap a player, then turn", CX, 200, &fonts::FreeSans9pt7b, C_DIM);
}

static void drawHistory() {
  ring(C_DIM);
  const HistRec* r = histAt(histSel);
  if (!r) {
    txt("HISTORY", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
    txt("No games yet", CX, 110, &fonts::FreeSansBold12pt7b, C_TEXT);
    txt(HW_BTN_HOLD " to end a game", CX, 140, &fonts::FreeSans9pt7b, C_DIM);
    return;
  }
  char b[40];
  snprintf(b, sizeof(b), "GAME %u (%d/%d)", (unsigned)r->gameNo, histSel + 1, hist.count);
  txt(b, CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  if (r->result == RES_WIN) {
    txt(r->winner, CX, 62, &fonts::FreeSansBold12pt7b, r->youWon ? C_GOLD : C_TEXT);
    txt(r->youWon ? "You won!" : "won", CX, 84, &fonts::FreeSans9pt7b, r->youWon ? C_GOLD : C_DIM);
  } else {
    txt("Draw", CX, 70, &fonts::FreeSansBold12pt7b, C_TEXT);
  }
  snprintf(b, sizeof(b), "%u rounds, %u min, %up", (unsigned)r->rounds, (unsigned)r->minutes, (unsigned)r->players);
  txt(b, CX, 104, &fonts::FreeSans9pt7b, C_DIM);
  // Your life over the game
  const int x0 = 52, x1 = 188, yTop = 120, yBot = 170;
  int lo = r->startLife, hi = r->startLife;
  for (int i = 0; i < r->nPts; i++) { lo = min(lo, (int)r->pts[i]); hi = max(hi, (int)r->pts[i]); }
  lo = min(lo, 0);
  if (hi == lo) hi = lo + 1;
  int ys = yBot - (r->startLife - lo) * (yBot - yTop) / (hi - lo);
  for (int x = x0; x < x1; x += 6) canvas.drawLine(x, ys, x + 3, ys, C_TRACK);  // dashed: starting life
  for (int i = 1; i < r->nPts; i++) {
    int xa = x0 + (i - 1) * (x1 - x0) / (r->nPts - 1);
    int xb = x0 + i * (x1 - x0) / (r->nPts - 1);
    int ya = yBot - (r->pts[i - 1] - lo) * (yBot - yTop) / (hi - lo);
    int yb = yBot - (r->pts[i] - lo) * (yBot - yTop) / (hi - lo);
    canvas.drawLine(xa, ya, xb, yb, r->youWon ? C_GOLD : C_TEXT);
  }
  snprintf(b, sizeof(b), "Final life %d", r->finalLife);
  txt(b, CX, 184, &fonts::FreeSans9pt7b, C_DIM);
  snprintf(b, sizeof(b), "Wins %u of %u", (unsigned)hist.wins, (unsigned)hist.games);
  txt(b, CX, 203, &fonts::FreeSansBold9pt7b, C_TEXT);
}

static void drawSettings() {
  ring(C_DIM);
  if (nameEditing) {
    txt("YOUR NAME", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
    const int cw = 18;
    int x0 = CX - (NAME_LEN * cw) / 2 + cw / 2;
    for (int i = 0; i < NAME_LEN; i++) {
      char ch[2] = {nameBuf[i], 0};
      int x = x0 + i * cw;
      txt(ch, x, 112, &fonts::FreeMonoBold12pt7b, i == namePos ? C_GOLD : C_TEXT);
      canvas.drawLine(x - 7, 126, x + 7, 126, i == namePos ? C_GOLD : C_TRACK);
    }
    txt("turn: letter", CX, 156, &fonts::FreeSans9pt7b, C_DIM);
    txt("tap: next   " HW_CLICK_SHORT ": done", CX, 176, &fonts::FreeSans9pt7b, C_DIM);
    return;
  }
  ensureSetItem();
  txt("SETTINGS", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  txt(SG_NAMES[pageArg()], CX, 54, &fonts::FreeSans9pt7b, C_DIM);
  static const char* names[S_COUNT] = {"Start life", "Mode", "Pod code", "Your color", "Your name", "Partner",
                                       "Opponents", "Life view", "Turn timer", HW_SOUND_LABEL, "Brightness", "Auto sleep",
                                       "Background", "Wi-Fi setup", "Update", "Font"};
  txt(names[setItem], CX, 82, &fonts::FreeSansBold12pt7b, C_DIM);
  char v[20];
  uint16_t vc = C_TEXT;
  switch (setItem) {
    case S_START:   snprintf(v, sizeof(v), "%d", settings.startLife); break;
    case S_MODE:    snprintf(v, sizeof(v), "%s", modeName()); break;
    case S_POD:     snprintf(v, sizeof(v), "%u", (unsigned)settings.pod); break;
    case S_SEAT:    snprintf(v, sizeof(v), "%s", SEAT_NAMES[settings.seat]); vc = SEAT_COLORS[settings.seat]; break;
    case S_NAME:    snprintf(v, sizeof(v), "%s", settings.name[0] ? settings.name : "(color)"); break;
    case S_PARTNER: snprintf(v, sizeof(v), "%s", settings.partner ? "On" : "Off"); break;
    case S_OPPS:    snprintf(v, sizeof(v), "%d", settings.oppCount); break;
    case S_VIEW:    snprintf(v, sizeof(v), "%s", settings.lifeView ? "Ring" : "Classic"); break;
    case S_FONT:    fontName(settings.font, v); break;
    case S_TURN:
      if (TURN_LIMITS[settings.turnLimit]) snprintf(v, sizeof(v), "%d min", TURN_LIMITS[settings.turnLimit]);
      else snprintf(v, sizeof(v), "Count up");
      break;
    case S_SOUND:   snprintf(v, sizeof(v), "%s", settings.sound ? "On" : "Off"); break;
    case S_BRIGHT:  snprintf(v, sizeof(v), "%d%%", settings.bright * 100 / 255); break;
    case S_IDLE:
      if (IDLE_MINUTES[settings.idle] == 0) snprintf(v, sizeof(v), "Off");
      else snprintf(v, sizeof(v), "%d min", IDLE_MINUTES[settings.idle]);
      break;
    case S_BG:
      if (assets::bg(bgSel)) snprintf(v, sizeof(v), "#%d", bgSel + 1);
      else snprintf(v, sizeof(v), (assets::hdr.bgMask & ((1u << assets::numBgs) - 1)) ? "None" : "None loaded");
      if (!assets::bg(bgSel)) vc = C_DIM;
      break;
    case S_WIFI:    snprintf(v, sizeof(v), "Start"); vc = C_HEAL; break;
    case S_UPDATE:  snprintf(v, sizeof(v), "v%s", FW_VERSION); vc = C_DIM; break;
  }
  txt(v, CX, 128, &fonts::FreeSansBold18pt7b, vc);
  char hint[32];
  snprintf(hint, sizeof(hint), "%s", setItem == S_NAME ? "turn: edit" : setItem == S_WIFI ? "turn: start" :
           setItem == S_UPDATE ? "turn: check" : "turn: change");
#if HW_HAS_BATTERY
  if (setItem == S_UPDATE) {
    char bt[32];
    int p = hw::batteryPct();
    if (p < 0) snprintf(bt, sizeof(bt), "On USB  %.2fV", hw::batteryMv() / 1000.0f);
    else       snprintf(bt, sizeof(bt), "Battery %d%%  %.2fV", p, hw::batteryMv() / 1000.0f);
    txt(bt, CX, 150, &fonts::FreeSans9pt7b, C_DIM);
  }
#endif
  txt(hint, CX, 168, &fonts::FreeSans9pt7b, C_DIM);
  // little bar of this page's items, so you can see there's more to tap through
  int g = pageArg(), cnt = 0, vis = 0, at = 0;
  while (cnt < 6 && SG_ITEMS[g][cnt] != 0xFF) {
    if (settingVisible(SG_ITEMS[g][cnt])) { if (SG_ITEMS[g][cnt] == setItem) at = vis; vis++; }
    cnt++;
  }
  if (vis > 1) {
    txt("tap: next", CX, 188, &fonts::FreeSans9pt7b, C_DIM);
    int x0 = CX - (vis - 1) * 7;
    for (int i = 0; i < vis; i++) canvas.fillRect(x0 + i * 14 - 4, 203, 9, 3, i == at ? C_TEXT : C_TRACK);
  }
}

static void drawColorPicker() {
  bool any = false;
  for (int s = 0; s < NUM_SEATS; s++) if (seatAvailable((uint8_t)s)) any = true;
  uint16_t col = any ? SEAT_COLORS[colorSel] : C_DIM;
  ring(col);
  char b[16];
  snprintf(b, sizeof(b), "POD %u", (unsigned)settings.pod);
  txt(b, CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  txt("Pick your color", CX, 66, &fonts::FreeSans9pt7b, C_DIM);
  if (!any) {
    txt("Table full", CX, 112, &fonts::FreeSansBold18pt7b, C_TEXT);
    txt("6 colors in use", CX, 146, &fonts::FreeSans9pt7b, C_DIM);
    return;
  }
  canvas.fillTriangle(22, 108, 34, 98, 34, 118, C_DIM);
  canvas.fillTriangle(218, 108, 206, 98, 206, 118, C_DIM);
  txtArrows(SEAT_NAMES[colorSel], 108, &fonts::FreeSansBold18pt7b, col);
  // all six: free ones solid, taken ones crossed out
  for (int s = 0; s < NUM_SEATS; s++) {
    int x = CX - 5 * 13 + s * 26, y = 150;
    if (seatAvailable((uint8_t)s)) {
      canvas.fillCircle(x, y, s == colorSel ? 9 : 7, SEAT_COLORS[s]);
      if (s == colorSel) canvas.drawCircle(x, y, 11, C_TEXT);
    } else {
      canvas.drawCircle(x, y, 7, C_TRACK);
      canvas.drawLine(x - 5, y - 5, x + 5, y + 5, C_DIM);
      canvas.drawLine(x - 5, y + 5, x + 5, y - 5, C_DIM);
    }
  }
  txt("tap: choose", CX, 186, &fonts::FreeSansBold9pt7b, C_GOOD);
}

static void drawOrder() {
  uint8_t rem[NUM_SEATS];
  int m = orderRemaining(rem);
  uint8_t cand = m ? rem[orderCand % m] : 0;
  ring(m ? SEAT_COLORS[cand] : C_DIM);
  txt("TURN ORDER", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  char b[24];
  snprintf(b, sizeof(b), "Seat %d of %d", orderPos + 1, orderPos + m);
  txt(b, CX, 66, &fonts::FreeSans9pt7b, C_DIM);
  if (m) {
    char nm[16];
    pidName(pidForSeat(cand), nm, sizeof(nm));
    canvas.fillTriangle(22, 106, 34, 96, 34, 116, C_DIM);
    canvas.fillTriangle(218, 106, 206, 96, 206, 116, C_DIM);
    txtArrows(nm, 106, &fonts::FreeSansBold18pt7b, SEAT_COLORS[cand]);
  }
  // placed so far, then the rest
  int total = orderPos + m;
  int x0 = CX - (total - 1) * 11;
  for (int k = 0; k < orderPos; k++) {
    canvas.fillCircle(x0 + k * 22, 148, 7, SEAT_COLORS[orderPicked[k]]);
    snprintf(b, sizeof(b), "%d", k + 1);
    txt(b, x0 + k * 22, 164, &fonts::FreeSans9pt7b, C_DIM);
  }
  for (int k = orderPos; k < total; k++) canvas.drawCircle(x0 + k * 22, 148, 7, C_TRACK);
  txt("tap: place", CX, 183, &fonts::FreeSansBold9pt7b, C_GOOD);
  txt(HW_CLICK_SHORT ": cancel", CX, 201, &fonts::FreeSans9pt7b, C_DIM);
}

static void drawEndGame() {
  ring(C_BAD);
  txt("END GAME", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  uint8_t ps[MAX_PIDS];
  int n = participants(ps, false);
  int opts = n + 2;
  endSel = ((endSel % opts) + opts) % opts;
  char v[20];
  uint16_t vc = C_TEXT;
  const char* label = "Winner?";
  if (endSel < n) { pidName(ps[endSel], v, sizeof(v)); vc = pidColor(ps[endSel]); }
  else if (endSel == n) { snprintf(v, sizeof(v), "Draw"); label = "Result"; }
  else { snprintf(v, sizeof(v), "Just reset"); label = "No result"; vc = C_DIM; }
  txt(label, CX, 72, &fonts::FreeSans9pt7b, C_DIM);
  canvas.fillTriangle(22, 104, 34, 94, 34, 114, C_DIM);
  canvas.fillTriangle(218, 104, 206, 94, 206, 114, C_DIM);
  txtArrows(v, 104, &fonts::FreeSansBold18pt7b, vc);
  txt("tap: confirm", CX, 146, &fonts::FreeSansBold9pt7b, C_GOOD);
  txt(HW_BTN_CLICK ": cancel", CX, 168, &fonts::FreeSansBold9pt7b, C_DIM);
  if (usesRadio()) txt("resets every dial", CX, 194, &fonts::FreeSans9pt7b, C_WARN);
}

static void drawToast() {
  if (!toastUntil || (int32_t)(millis() - toastUntil) >= 0) return;
  canvas.fillRoundRect(26, 46, 188, 28, 8, C_BG);
  canvas.drawRoundRect(26, 46, 188, 28, 8, toastColor);
  txt(toastText, CX, 60, &fonts::FreeSansBold9pt7b, toastColor, 1.0f, textdatum_t::middle_center, 172);
}

static void drawTitleCard(PageRef r, bool picker) {
  Page pg = r.pg;
  const char* title = "";
  const char* sub   = "";
  char sum[32] = "";
  uint16_t col = C_DIM;
  int n = oppCount();
  switch (pg) {
    case P_LIFE:
      title = "Life"; sub = "Your life total"; col = SEAT_COLORS[settings.seat];
      snprintf(sum, sizeof(sum), "%d life", game.life);
      break;
    case P_CMD: {
      title = "Commander"; sub = "Damage by commander"; col = C_WARN;
      int mx = 0;
      for (int i = 0; i < n; i++) mx = max(mx, (int)max(game.cmd[i][0], game.cmd[i][1]));
      snprintf(sum, sizeof(sum), "Highest: %d", mx);
      break;
    }
    case P_ATTACK:
      title = "Attack"; sub = "Damage, infect, heal"; col = C_BAD;
      snprintf(sum, sizeof(sum), "%d opponent%s", n, n == 1 ? "" : "s");
      break;
    case P_POISON:
      title = "Poison"; sub = "Counters on you"; col = C_POISON;
      snprintf(sum, sizeof(sum), "%d / 10", game.poison);
      break;
    case P_COUNTER: {
      const CtrDef& d = CTRS[r.arg];
      title = d.name; sub = "Counter"; col = d.color;
      if (d.flags & CF_FLAG) snprintf(sum, sizeof(sum), "%s", game.ctr[r.arg] ? "Yes" : "No");
      else snprintf(sum, sizeof(sum), "%d", game.ctr[r.arg]);
      break;
    }
    case P_SHARED: {
      title = "Shared"; sub = "Monarch, day / night"; col = C_GOLD;
      char nm[16];
      pidName(game.monarch, nm, sizeof(nm));
      snprintf(sum, sizeof(sum), "Monarch: %s", nm);
      break;
    }
    case P_TURN: {
      title = "Turns"; sub = "Turn order and clock";
      col = game.round ? pidColor(game.active) : C_DIM;
      if (game.round) {
        char nm[16];
        pidName(game.active, nm, sizeof(nm));
        snprintf(sum, sizeof(sum), "R%u - %s", (unsigned)game.round, nm);
      } else snprintf(sum, sizeof(sum), "Not started");
      break;
    }
    case P_TABLE:
      title = "Table"; sub = "Everyone's life"; col = SEAT_COLORS[settings.seat];
      snprintf(sum, sizeof(sum), "Pod %u - %d players", (unsigned)settings.pod, n + (isWatch() ? 0 : 1));
      break;
    case P_HISTORY:
      title = "History"; sub = "Past games"; col = C_GOLD;
      snprintf(sum, sizeof(sum), "Wins %u of %u", (unsigned)hist.wins, (unsigned)hist.games);
      break;
    case P_SETTINGS: {
      static const char* subs[NUM_SG] = {"Name, color, partner", "Life, mode, pod, timer",
                                         "View, font, background", "Setup page, updates"};
      title = SG_NAMES[r.arg]; sub = subs[r.arg]; col = C_DIM;
      snprintf(sum, sizeof(sum), "%s - %s", modeName(),
               settings.name[0] ? settings.name : SEAT_NAMES[settings.seat]);
      break;
    }
  }
  ring(col);
  if (picker) {
    txt("GO TO", CX, 40, &fonts::FreeSansBold9pt7b, C_DIM);
    canvas.fillTriangle(22, 100, 34, 90, 34, 110, C_DIM);
    canvas.fillTriangle(218, 100, 206, 90, 206, 110, C_DIM);
  }
  txt(title, CX, 100, &fonts::FreeSansBold18pt7b, C_TEXT);
  txt(sub, CX, 134, &fonts::FreeSans9pt7b, C_DIM);
  txt(sum, CX, 164, &fonts::FreeSansBold12pt7b, col == C_DIM ? C_TEXT : col);
  if (picker) txt(HW_PICK_OPEN, CX, 198, &fonts::FreeSans9pt7b, C_DIM);
}

// The card shown while picking a section (click, then turn)
static void drawSectionCard(int sec) {
  static const char* subs[NUM_SEC] = {"Life, commander, poison", "Energy, treasure, tax...",
                                      "Players, turns, monarch", "Past games", "Player, display, Wi-Fi"};
  static const uint16_t cols[NUM_SEC] = {C_BAD, C_GOLD, C_HEAL, C_GOLD, C_DIM};
  char sum[32] = "";
  uint16_t col = sec == SEC_DAMAGE ? SEAT_COLORS[settings.seat] : cols[sec];
  switch (sec) {
    case SEC_DAMAGE:   snprintf(sum, sizeof(sum), "%d life", game.life); break;
    case SEC_COUNTERS: {
      int act = 0;
      for (int c = 0; c < NUM_PCTR; c++) if (game.ctr[c]) act++;
      snprintf(sum, sizeof(sum), act ? "%d in use" : "None yet", act);
      break;
    }
    case SEC_TABLE:
      if (game.round) {
        char nm[16];
        pidName(game.active, nm, sizeof(nm));
        snprintf(sum, sizeof(sum), "R%u - %s", (unsigned)game.round, nm);
      } else snprintf(sum, sizeof(sum), "Not started");
      break;
    case SEC_GAME:     snprintf(sum, sizeof(sum), "Wins %u of %u", (unsigned)hist.wins, (unsigned)hist.games); break;
    case SEC_SETTINGS: snprintf(sum, sizeof(sum), "%s", modeName()); break;
  }
  ring(col);
  txt("GO TO", CX, 40, &fonts::FreeSansBold9pt7b, C_DIM);
  canvas.fillTriangle(22, 100, 34, 90, 34, 110, C_DIM);
  canvas.fillTriangle(218, 100, 206, 90, 206, 110, C_DIM);
  txtArrows(SEC_NAMES[sec], 100, &fonts::FreeSansBold18pt7b, C_TEXT);
  txt(subs[sec], CX, 134, &fonts::FreeSans9pt7b, C_DIM);
  txt(sum, CX, 164, &fonts::FreeSansBold12pt7b, col == C_DIM ? C_TEXT : col);
  txt(HW_PICK_OPEN, CX, 198, &fonts::FreeSans9pt7b, C_DIM);
  int vis = 0, at = 0;   // dots: one per available section
  for (int i = 0; i < NUM_SEC; i++) if (sectionVisible(i)) { if (i == sec) at = vis; vis++; }
  drawDots(vis, at);
}

static void draw() {
  int n;
  PageRef ref = currentRef(&n);
  Page pg = ref.pg;
  const uint8_t* bgImg = (pg == P_LIFE && !colorPicking && !orderOpen && !endOpen && !pickerOpen && !titleShowing())
                         ? assets::bg(bgSel) : nullptr;
#if defined(BOARD_WAVESHARE_KNOB)
  if (bgImg) canvas.drawBackground240(bgImg);       // stored at 240x240, scaled to the knob's screen
#else
  if (bgImg && canvas.getBuffer()) memcpy(canvas.getBuffer(), bgImg, assets::BG_BYTES);
#endif
  else canvas.fillSprite(C_BG);
  if (colorPicking) {
    drawColorPicker();
  } else if (orderOpen) {
    drawOrder();
  } else if (endOpen) {
    drawEndGame();
  } else if (pickerOpen) {
    drawSectionCard(pickerIdx);
  } else if (titleShowing()) {
    drawTitleCard(ref, false);
    drawDots(n, pageIdx);
  } else {
    switch (pg) {
      case P_LIFE:     drawLife();     break;
      case P_CMD:      drawCmd();      break;
      case P_ATTACK:   drawAttack();   break;
      case P_POISON:   drawPoison();   break;
      case P_COUNTER:  drawCounter(ref.arg); break;
      case P_SHARED:   drawShared();   break;
      case P_TURN:     drawTurn();     break;
      case P_TABLE:    drawTable();    break;
      case P_HISTORY:  drawHistory();  break;
      case P_SETTINGS: drawSettings(); break;
    }
    drawUndoPill();
    drawToast();
    drawDots(n, pageIdx);
  }
  if (sleepWarned) {
    uint32_t idleMs = (uint32_t)IDLE_MINUTES[settings.idle] * 60000UL;
    uint32_t nowMs = millis();
    uint32_t sinceInput = nowMs - lastInput, sinceAct = nowMs - lastActivity;
    uint32_t idleFor = sinceInput < sinceAct ? sinceInput : sinceAct;
    int secs = idleFor >= idleMs ? 0 : (int)((idleMs - idleFor + 999) / 1000);
    char b[32];
    snprintf(b, sizeof(b), "Sleeping in %ds", secs);
    canvas.fillRoundRect(26, 46, 188, 28, 8, C_BG);
    canvas.drawRoundRect(26, 46, 188, 28, 8, C_WARN);
    txt(b, CX, 60, &fonts::FreeSansBold9pt7b, C_WARN);
  }
  hw::push(canvas);
}

// ======================= Wi-Fi: setup page + updates =======================
// Setup mode: the Dial makes its own Wi-Fi network and serves a settings page at
// 192.168.4.1 (no internet involved). Update: the Dial joins your home Wi-Fi, asks
// GitHub for the latest release and installs its -ota.bin. Pod radio is paused for both.
static WebServer* web        = nullptr;
static DNSServer* dns        = nullptr;
static char       apName[33] = "";
static uint32_t   setupSeenAt = 0;
static bool       setupLeave  = false;
static bool       updAfterSetup  = false;   // page asked to check for an update on the way out
static String     updPass;                  // home Wi-Fi password: in memory only, wiped after use
static bool       setupReboot = false;
static const uint32_t SETUP_TIMEOUT_MS = 10UL * 60UL * 1000UL;

// Restart without dropping battery power: keep the power latch pin held through the reset.
static void safeRestart() { hw::restart(); }

static String jsonStr(const String& s) {
  String o = "\"";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o + "\"";
}

// Settings shared by the Wi-Fi page and the USB link. `get` returns false if a key wasn't sent.
typedef std::function<bool(const char*, String&)> ArgFn;

static String stateJson() {
  String j = "{";
  j += "\"version\":" + jsonStr(FW_VERSION) + ",\"board\":" + jsonStr(FW_BOARD) + ",\"ap\":" + jsonStr(apName);
  j += ",\"name\":" + jsonStr(settings.name);
  j += ",\"seat\":" + String(settings.seat) + ",\"partner\":" + String(settings.partner);
  j += ",\"startLife\":" + String(settings.startLife) + ",\"mode\":" + String(settings.mode);
  j += ",\"pod\":" + String(settings.pod) + ",\"opps\":" + String(settings.oppCount);
  j += ",\"turn\":" + String(settings.turnLimit) + ",\"view\":" + String(settings.lifeView);
  j += ",\"bright\":" + String(settings.bright) + ",\"sound\":" + String(settings.sound);
  j += ",\"idle\":" + String(settings.idle) + ",\"bg\":" + String((int)(assets::bg(bgSel) ? bgSel : -1));
  j += ",\"bgs\":" + String((unsigned)assets::hdr.bgMask) + ",\"nbg\":" + String(assets::numBgs);
  j += ",\"icons\":" + String((unsigned long)assets::iconMaskAll());
  j += ",\"font\":" + String(fontExists(settings.font) ? settings.font : 0) + ",\"fonts\":[";
  uint8_t fid = 0;
  do {                                     // every font you can pick: [id, name]
    char fn[16];
    fontName(fid, fn);
    j += String(fid ? "," : "") + "[" + String(fid) + "," + jsonStr(fn) + "]";
    fid = nextFont(fid, 1);
  } while (fid);
  j += "]";
  j += ",\"wssid\":" + jsonStr(prefs.getString("wssid", "")) + ",\"repo\":" + jsonStr(prefs.getString("repo", ""));
  j += ",\"upd\":" + String(setupForUpdate ? 1 : 0) + ",\"hist\":" + String(hist.count);
  j += "}";
  return j;
}

// Returns "" when saved, otherwise a message for the user.
static String applySettings(ArgFn get) {
  String v;
  auto num = [&](const char* k, int lo, int hi, int def) -> int {
    return get(k, v) ? constrain((int)v.toInt(), lo, hi) : def;
  };
  if (get("repo", v)) {
    String r = v;
    r.trim();
    r.replace("https://github.com/", "");
    r.replace("http://github.com/", "");
    while (r.endsWith("/")) r.remove(r.length() - 1);
    if (r.endsWith(".git")) r.remove(r.length() - 4);
    bool okRepo = r.length() == 0 || (r.indexOf('/') > 0 && r.indexOf('/') == r.lastIndexOf('/'));
    for (size_t i = 0; okRepo && i < r.length(); i++)
      okRepo = isalnum((unsigned char)r[i]) || strchr("-_./", r[i]);
    if (!okRepo) return "GitHub repo should look like owner/name";
    prefs.putString("repo", r.substring(0, 100));
  }
  uint8_t oldMode = settings.mode, oldPod = settings.pod;
  if (get("name", v)) {
    String in = v;
    in.toUpperCase();
    char nm[NAME_LEN + 1] = {0};
    int n = 0;
    for (size_t i = 0; i < in.length() && n < NAME_LEN; i++)
      if (in[i] && strchr(NAME_CHARS, in[i])) nm[n++] = in[i];
    while (n > 0 && nm[n - 1] == ' ') nm[--n] = 0;
    memcpy(settings.name, nm, sizeof(settings.name));
  }
  settings.seat      = (uint8_t)num("seat", 0, NUM_SEATS - 1, settings.seat);
  settings.partner   = (uint8_t)num("partner", 0, 1, settings.partner);
  int sl = num("startLife", 1, 99, settings.startLife);
  if (sl == 20 || sl == 30 || sl == 40) settings.startLife = (uint8_t)sl;
  settings.mode      = (uint8_t)num("mode", 0, 3, settings.mode);
  settings.pod       = (uint8_t)num("pod", 1, 99, settings.pod);
  settings.oppCount  = (uint8_t)num("opps", 1, MAX_OPP, settings.oppCount);
  settings.turnLimit = (uint8_t)num("turn", 0, 5, settings.turnLimit);
  settings.lifeView  = (uint8_t)num("view", 0, 1, settings.lifeView);
  int f = num("font", 0, 255, settings.font);
  if (fontExists((uint8_t)f)) settings.font = (uint8_t)f;
  settings.bright    = (uint8_t)num("bright", 16, 255, settings.bright);
  settings.sound     = (uint8_t)num("sound", 0, 1, settings.sound);
  settings.idle      = (uint8_t)num("idle", 0, 3, settings.idle);
  int b = num("bg", -1, assets::MAX_BGS - 1, bgSel);
  if (b == -1 || assets::bg(b)) { bgSel = (int8_t)b; prefs.putChar("bg", bgSel); }
  hw::setBrightness(settings.bright);
  if (settings.mode != oldMode || settings.pod != oldPod) {   // new table: forget old opponents
    memset(game.oppUsed, 0, sizeof(game.oppUsed));
    memset(live, 0, sizeof(live));
    saveGame();
  }
  if (get("wssid", v)) prefs.putString("wssid", v.substring(0, 32));
  // The Wi-Fi password is never saved; see updPass.
  saveSettings();
  dirty = true;
  return "";
}

// ---- History export (USB "HIST", Wi-Fi page /history.csv)
static const char* resultName(const HistRec& r) {
  return r.result == RES_WIN ? "win" : r.result == RES_DRAW ? "draw" : "reset";
}
static String macStr() {
  char b[18];
  snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", myMac[0], myMac[1], myMac[2], myMac[3], myMac[4], myMac[5]);
  return b;
}
static String historyJson() {
  String j = "{\"dial\":" + jsonStr(macStr()) + ",\"name\":" + jsonStr(settings.name) + ",\"board\":" + jsonStr(FW_BOARD);
  j += ",\"version\":" + jsonStr(FW_VERSION) + ",\"games\":" + String(hist.games) + ",\"wins\":" + String(hist.wins);
  j += ",\"recs\":[";
  for (int i = 0; i < hist.count; i++) {
    const HistRec& r = *histAt(i);
    if (i) j += ",";
    j += "{\"gameNo\":" + String(r.gameNo) + ",\"result\":" + jsonStr(resultName(r));
    j += ",\"youWon\":" + String(r.youWon) + ",\"winner\":" + jsonStr(String(r.winner).substring(0, NAME_LEN));
    j += ",\"rounds\":" + String(r.rounds) + ",\"players\":" + String(r.players) + ",\"minutes\":" + String(r.minutes);
    j += ",\"startLife\":" + String(r.startLife) + ",\"finalLife\":" + String(r.finalLife) + ",\"life\":[";
    for (int k = 0; k < r.nPts && k < HIST_PTS; k++) { if (k) j += ","; j += String(r.pts[k]); }
    j += "]}";
  }
  return j + "]}";
}
static void webHistoryCsv() {
  setupSeenAt = millis();
  String c = "game,result,you_won,winner,rounds,players,minutes,start_life,final_life,life_over_game\r\n";
  for (int i = hist.count - 1; i >= 0; i--) {   // oldest first reads better in a spreadsheet
    const HistRec& r = *histAt(i);
    c += String(r.gameNo) + "," + resultName(r) + "," + (r.youWon ? "yes" : "no") + ",";
    String w = String(r.winner).substring(0, NAME_LEN);
    w.replace(",", " ");
    c += w + "," + String(r.rounds) + "," + String(r.players) + "," + String(r.minutes) + ",";
    c += String(r.startLife) + "," + String(r.finalLife) + ",";
    for (int k = 0; k < r.nPts && k < HIST_PTS; k++) { if (k) c += " "; c += String(r.pts[k]); }
    c += "\r\n";
  }
  web->sendHeader("Content-Disposition", "attachment; filename=\"mtg-dial-history.csv\"", false);
  web->send(200, "text/csv", c);
}

// Page's "Check for update": remember the password in memory, leave setup, then update.
static void webUpdateNow() {
  setupSeenAt = millis();
  if (web->hasArg("wssid") && web->arg("wssid").length()) prefs.putString("wssid", web->arg("wssid").substring(0, 32));
  if (web->hasArg("repo")) {
    String err = applySettings([](const char* k, String& out) {
      if (strcmp(k, "repo") || !web->hasArg(k)) return false;
      out = web->arg(k);
      return true;
    });
    if (err.length()) { web->send(400, "text/plain", err); return; }
  }
  if (!prefs.getString("wssid", "").length()) { web->send(400, "text/plain", "Enter your home Wi-Fi name"); return; }
  if (!prefs.getString("repo", "").length()) { web->send(400, "text/plain", "Enter the GitHub repo (owner/name)"); return; }
  updPass = web->hasArg("wpass") ? web->arg("wpass").substring(0, 64) : String("");
  web->send(200, "text/plain", "ok");
  updAfterSetup = true;
  setupLeave = true;
}

static void webState() {
  setupSeenAt = millis();
  web->send(200, "application/json", stateJson());
}

static void webSave() {
  setupSeenAt = millis();
  String err = applySettings([](const char* k, String& out) {
    if (!web->hasArg(k)) return false;
    out = web->arg(k);
    return true;
  });
  if (err.length()) web->send(400, "text/plain", err);
  else web->send(200, "text/plain", "ok");
}

static void webUploadDone() {
  setupSeenAt = millis();
  bool ok = !Update.hasError();
  web->send(ok ? 200 : 500, "text/plain", ok ? "ok" : Update.errorString());
  if (ok) { setupLeave = true; setupReboot = true; }
}

static void webUploadChunk() {
  setupSeenAt = millis();
  HTTPUpload& up = web->upload();
  if (up.status == UPLOAD_FILE_START) {
    saveGame();
    Update.begin(UPDATE_SIZE_UNKNOWN);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.isRunning() && Update.write(up.buf, up.currentSize) != up.currentSize) Update.abort();
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.isRunning()) Update.end(true);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
  }
}

static void drawSetupScreen() {
  canvas.fillSprite(C_BG);
  ring(C_HEAL);
  txt(setupForUpdate ? "UPDATE" : "WI-FI SETUP", CX, 34, &fonts::FreeSansBold9pt7b, C_DIM);
  txt("Join this Wi-Fi:", CX, 66, &fonts::FreeSans9pt7b, C_DIM);
  txt(apName, CX, 90, &fonts::FreeSansBold9pt7b, C_TEXT);
  txt("then open", CX, 118, &fonts::FreeSans9pt7b, C_DIM);
  txt("192.168.4.1", CX, 142, &fonts::FreeSansBold12pt7b, C_HEAL);
  char b[24];
  int n = WiFi.softAPgetStationNum();
  snprintf(b, sizeof(b), n ? "%d connected" : "waiting...", n);
  txt(b, CX, 170, &fonts::FreeSans9pt7b, n ? C_GOOD : C_DIM);
  txt(HW_BTN_CLICK ": done", CX, 196, &fonts::FreeSans9pt7b, C_DIM);
  hw::push(canvas);
}

static void startSetupMode() {
  netRequest = NET_NONE;
  saveGame();
  saveSettings();
  stopRadio();
  uint8_t mac[6];
  WiFi.mode(WIFI_AP);
  WiFi.softAPmacAddress(mac);
  char who[NAME_LEN + 1];
  snprintf(who, sizeof(who), "%s", settings.name[0] ? settings.name : SEAT_NAMES[settings.seat]);
  for (char* p = who; *p; p++) if (*p == ' ') *p = '-';
  snprintf(apName, sizeof(apName), "MTG-Dial-%s-%02X", who, mac[5]);
  WiFi.softAP(apName);
  delay(100);
  dns = new DNSServer();
  dns->start(53, "*", WiFi.softAPIP());
  web = new WebServer(80);
  web->on("/", HTTP_GET, []() { setupSeenAt = millis(); web->send_P(200, "text/html", WEB_PAGE); });
  web->on("/api/state", HTTP_GET, webState);
  web->on("/api/save", HTTP_POST, webSave);
  web->on("/history.csv", HTTP_GET, webHistoryCsv);
  web->on("/api/update", HTTP_POST, webUpdateNow);
  web->on("/api/exit", HTTP_POST, []() { web->send(200, "text/plain", "ok"); setupLeave = true; });
  web->on("/update", HTTP_POST, webUploadDone, webUploadChunk);
  web->onNotFound([]() {   // phones probe random URLs to detect a sign-in page: send them to ours
    web->sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    web->send(302, "text/plain", "");
  });
  web->begin();
  netMode = NET_SETUP;
  setupLeave = setupReboot = false;
  setupSeenAt = millis();
  screenDimmed = sleepWarned = false;
  hw::setBrightness(settings.bright);
  drawSetupScreen();
}

static void leaveSetupMode() {
  web->stop();
  dns->stop();
  delete web; web = nullptr;
  delete dns; dns = nullptr;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  netMode = NET_NONE;
  if (setupReboot) {
    canvas.fillSprite(C_BG);
    ring(C_GOOD);
    txt("Installed!", CX, 110, &fonts::FreeSansBold12pt7b, C_GOOD);
    txt("Restarting...", CX, 140, &fonts::FreeSans9pt7b, C_DIM);
    hw::push(canvas);
    delay(1200);
    safeRestart();
  }
  setupForUpdate = false;
  if (updAfterSetup) {               // the page asked for an update: do it now (runUpdate takes over)
    updAfterSetup = false;
    netRequest = NET_UPDATE;
    dirty = true;
    return;
  }
  // Back to normal, with whatever was changed on the page
  cmdIdx = 0; cmdK = 0; atkMask = 0; tableSel = PID_NONE;
  if (usesRadio()) startRadio();
  if (isPod()) podChangedAt = millis();
  lastInput = lastActivity = millis();
  showToast("Settings saved", C_GOOD);
  dirty = true;
}

static void setupLoop() {
  static uint32_t lastDraw = 0;
  dns->processNextRequest();
  web->handleClient();
  if (hw::btnClicked() || hw::btnHeld()) setupLeave = true;
  if (hw::touch().wasPressed()) setupSeenAt = millis();
  if (millis() - setupSeenAt > SETUP_TIMEOUT_MS) setupLeave = true;
  if (setupLeave) { delay(300); leaveSetupMode(); return; }
  if (millis() - lastDraw > 1000) { lastDraw = millis(); drawSetupScreen(); }
  delay(2);
}

// ---- Update over home Wi-Fi
// The Dial frees the canvas for the secure download, so these draw straight to its screen;
// the knob keeps its canvas (PSRAM) and pushes it after each change.
#if HW_KEEP_CANVAS
#define UPD_GFX canvas
static void updFlush() { hw::push(canvas); }
#else
#define UPD_GFX M5Dial.Display
static void updFlush() {}
#endif
static void dtxt(const char* s, int y, const lgfx::IFont* f, uint16_t c) {
  auto& d = UPD_GFX;
#if HW_KEEP_CANVAS
  fitText(d, s, CX, y, f);
#else
  d.setFont(f);                    // the Dial's screen can't be read back, which smooth fonts need
  d.setTextSize(1.0f);
  int w = d.textWidth(s), room = textRoom(CX, y, f, 1.0f);
  if (w > room && room > 0) d.setTextSize((float)room / w);
#endif
  d.setTextColor(c, C_BG);
  d.setTextDatum(textdatum_t::middle_center);
  d.drawString(s, CX, y);
}

static void updScreen(const char* title, const char* l1, const char* l2, uint16_t c) {
  auto& d = UPD_GFX;
  d.fillScreen(C_BG);
  d.fillCircle(CX, CY, 119, c);
  d.fillCircle(CX, CY, 111, C_BG);
  dtxt("UPDATE", 34, &fonts::FreeSansBold9pt7b, C_DIM);
  dtxt(title, 96, &fonts::FreeSansBold12pt7b, c);
  if (l1) dtxt(l1, 130, &fonts::FreeSans9pt7b, C_TEXT);
  if (l2) dtxt(l2, 156, &fonts::FreeSans9pt7b, C_DIM);
  updFlush();
}

static void updBar(int pct) {
  auto& d = UPD_GFX;
  d.drawRoundRect(40, 178, 160, 14, 7, C_DIM);
  d.fillRoundRect(42, 180, max(0, min(156, 156 * pct / 100)), 10, 5, C_GOOD);
  updFlush();
}

static void parseVer(const String& v, int out[3]) {
  out[0] = out[1] = out[2] = 0;
  const char* p = v.c_str();
  while (*p && !isdigit((unsigned char)*p)) p++;
  sscanf(p, "%d.%d.%d", &out[0], &out[1], &out[2]);
}
static bool verNewer(const String& a, const String& b) {   // a > b ?
  int x[3], y[3];
  parseVer(a, x); parseVer(b, y);
  for (int i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] > y[i];
  return false;
}

// Waits for the button (or `ms`); returns true if the ring was turned right instead.
static bool updWait(uint32_t ms, bool allowTurn) {
  long base = hw::encoder();
  uint32_t t0 = millis();
  while (!ms || millis() - t0 < ms) {
    hw::update();
    if (hw::btnClicked() || hw::btnHeld()) return false;
    if (allowTurn && (hw::encoder() - base) * ENC_DIR >= ENC_DIV) return true;
    if (allowTurn && (hw::encoder() - base) * ENC_DIR <= -ENC_DIV) return false;
    delay(10);
  }
  return false;
}

static void updFinish(bool restart) {
  WiFi.disconnect(true, true);      // also drops the Wi-Fi driver's copy of the credentials
  WiFi.mode(WIFI_OFF);
  if (restart) safeRestart();
#if !HW_KEEP_CANVAS
  canvas.createSprite(hw::W, hw::H);
#endif
  netMode = NET_NONE;
  if (usesRadio()) startRadio();
  lastInput = lastActivity = millis();
  dirty = true;
}

static void runUpdate() {
  netRequest = NET_NONE;
  String ssid = prefs.getString("wssid", ""), repo = prefs.getString("repo", "");
  String pass = updPass;
  updPass = "";                     // used once, never kept
  if (!ssid.length()) { showToast("Set home Wi-Fi first", C_WARN); return; }
  if (!repo.length()) { showToast("Set GitHub repo first", C_WARN); return; }
  netMode = NET_UPDATE;
  saveGame();
  saveSettings();
  stopRadio();
#if !HW_KEEP_CANVAS
  canvas.deleteSprite();          // frees ~115 KB for the secure download
#endif
  hw::setBrightness(settings.bright);

  updScreen("Connecting", ssid.c_str(), HW_BTN_CLICK ": cancel", C_HEAL);
  WiFi.persistent(false);           // don't let the Wi-Fi driver save the password to flash
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());
  pass = "";
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    hw::update();
    if (hw::btnClicked()) { updFinish(false); return; }
    delay(100);
  }
  if (WiFi.status() != WL_CONNECTED) {
    updScreen("No Wi-Fi", "Couldn't join", ssid.c_str(), C_BAD);
    updWait(8000, false);
    updFinish(false);
    return;
  }

  updScreen("Checking", repo.c_str(), nullptr, C_HEAL);
  String tag, url;
  {
    WiFiClientSecure client;
    client.setInsecure();         // the download is still checked by the updater before it's used
    HTTPClient http;
    http.setUserAgent("MTG-Dial/" FW_VERSION);
    http.setTimeout(15000);
    int code = -1;
    if (http.begin(client, "https://api.github.com/repos/" + repo + "/releases/latest")) {
      http.addHeader("Accept", "application/vnd.github+json");
      code = http.GET();
    }
    if (code != 200) {
      http.end();
      char b[32];
      snprintf(b, sizeof(b), code == 404 ? "No releases found" : "GitHub error %d", code);
      updScreen("Can't check", b, repo.c_str(), C_BAD);
      updWait(8000, false);
      updFinish(false);
      return;
    }
    String body = http.getString();
    http.end();
    int t = body.indexOf("\"tag_name\"");
    if (t >= 0) {
      int q1 = body.indexOf('"', body.indexOf(':', t) + 1), q2 = body.indexOf('"', q1 + 1);
      if (q1 > 0 && q2 > q1) tag = body.substring(q1 + 1, q2);
    }
    const String want = String("mtg-dial-") + FW_BOARD + "-";
    int pos = 0;
    while ((pos = body.indexOf("\"browser_download_url\"", pos)) >= 0) {
      int q1 = body.indexOf('"', body.indexOf(':', pos) + 1), q2 = body.indexOf('"', q1 + 1);
      if (q1 < 0 || q2 < 0) break;
      String u = body.substring(q1 + 1, q2);
      String file = u.substring(u.lastIndexOf('/') + 1);
      if (file.startsWith(want) && file.endsWith("-ota.bin")) { url = u; break; }
      pos = q2;
    }
  }

  if (!tag.length() || !url.length()) {
    updScreen("Can't update", "Latest release has no", "firmware for this Dial", C_BAD);
    updWait(8000, false);
    updFinish(false);
    return;
  }
  if (!verNewer(tag, FW_VERSION)) {
    String l = String("You have ") + FW_VERSION;
    updScreen("Up to date", l.c_str(), nullptr, C_GOOD);
    updWait(4000, false);
    updFinish(false);
    return;
  }
  String l1 = String(FW_VERSION) + "  ->  " + tag;
  updScreen("Update?", l1.c_str(), "turn right: install", C_GOLD);
  dtxt(HW_BTN_CLICK ": cancel", 180, &fonts::FreeSans9pt7b, C_DIM);
  updFlush();
  if (!updWait(0, true)) { updFinish(false); return; }

  updScreen("Installing", tag.c_str(), "don't unplug", C_GOLD);
  updBar(0);
  WiFiClientSecure client;
  client.setInsecure();
  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.onProgress([](int cur, int total) {
    static int last = -1;
    int pct = total > 0 ? (int)(100LL * cur / total) : 0;
    if (pct != last) { last = pct; updBar(pct); }
  });
  t_httpUpdate_return r = httpUpdate.update(client, url);
  if (r == HTTP_UPDATE_OK) {
    updScreen("Updated!", tag.c_str(), "restarting...", C_GOOD);
    delay(1500);
    updFinish(true);
  }
  String err = httpUpdate.getLastErrorString();
  if (err.length() > 26) err = err.substring(0, 26);
  updScreen("Update failed", err.c_str(), "old firmware kept", C_BAD);
  updWait(10000, false);
  updFinish(false);
}

// ======================= Idle: dim + auto sleep =======================
static uint8_t dimLevel() { return (uint8_t)max(8, settings.bright * DIM_PERCENT / 100); }

static void wakeScreen() {
  screenDimmed = false;
  sleepWarned  = false;
  hw::setBrightness(settings.bright);
  dirty = true;
}

// M5 Dial: dropping HOLD cuts power only on battery; if we're still running afterward,
// USB is powering us. Waveshare knob: deep sleep until the knob turns (never returns).
static bool vbusReported() { return hw::usbPower(); }

static void tryPowerOff() {
  saveGame();
  saveSettings();
  hw::tryPowerOff();
}

static void goToSleep() {
  stopRadio();
  hw::setBrightness(0);
  tryPowerOff();                 // on battery we never get past this
  usbPowered = true;
  if (usesRadio()) startRadio();
  sleepWarned  = false;
  screenDimmed = true;
  hw::setBrightness(dimLevel());
  lastActivity = millis();
  dirty = true;
}

static void updateIdle(uint32_t now) {
  if (!screenDimmed && !sleepWarned && now - lastInput > DIM_MS) {
    screenDimmed = true;
    hw::setBrightness(dimLevel());
  }
  uint32_t idleMs = (uint32_t)IDLE_MINUTES[settings.idle] * 60000UL;
  if (!idleMs) { if (sleepWarned) { sleepWarned = false; dirty = true; } return; }
  uint32_t sinceInput = now - lastInput, sinceAct = now - lastActivity;
  uint32_t idleFor = sinceInput < sinceAct ? sinceInput : sinceAct;
  if (usbPowered || vbusReported()) {
    if (sleepWarned) { sleepWarned = false; dirty = true; }
    if (idleFor >= idleMs) {
      if (vbusReported()) { lastActivity = now; return; }
      tryPowerOff();
      lastActivity = now;
    }
    return;
  }
  if (!sleepWarned && idleFor + SLEEP_WARN_MS >= idleMs) {
    sleepWarned = true;
    hw::setBrightness(settings.bright);
    beep(2000, 200);
    dirty = true;
  } else if (sleepWarned && idleFor + SLEEP_WARN_MS < idleMs) {
    sleepWarned = false;
    hw::setBrightness(screenDimmed ? dimLevel() : settings.bright);
    dirty = true;
  }
  if (idleFor >= idleMs) goToSleep();
}

// ======================= Main =======================
static long floorDiv(long a, long b) {
  long q = a / b;
  if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
  return q;
}

// ======================= USB link (MTG Dial Flasher "Customize") =======================
// One command per line; every reply starts with OK, ERR, READY, K or MTGDIAL.
//   PING                    -> MTGDIAL <board> <version>
//   GET                     -> OK {settings json}
//   SET k=v&k=v (url-encoded, same keys as the Wi-Fi page) -> OK | ERR msg
//   IMGINFO                 -> OK icons=<mask> bgs=<mask> nbg=<n> nicons=<n> iconpx=<px>
//                              anim=<max bytes, 0 = none> animok=<0|1> animpx=<px>
//   PUT I|B <slot> <bytes>  -> READY, then raw bytes; backgrounds go in 1024-byte chunks,
//                              each answered with K. Ends with OK | ERR msg
//   PUT A 0 <bytes>         -> startup animation (Waveshare knob), streamed like a background
//   DEL I|B|A <slot>        -> OK | ERR msg
//   DIAG                    -> OK bat=<mV> usb=<0|1> enc=<count> heap=<bytes> psram=<bytes>
static const size_t USB_CHUNK = 1024;
static char   usbLine[1536];
static size_t usbLen = 0;

static int hexVal(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
static String urlDecode(const char* s, size_t n) {
  String o;
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '+') o += ' ';
    else if (s[i] == '%' && i + 2 < n + 0 && hexVal(s[i + 1]) >= 0 && hexVal(s[i + 2]) >= 0) {
      o += (char)(hexVal(s[i + 1]) * 16 + hexVal(s[i + 2]));
      i += 2;
    } else o += s[i];
  }
  return o;
}

// Looks up key `k` in an url-encoded "a=1&b=2" string.
static bool formGet(const char* form, const char* k, String& out) {
  size_t kl = strlen(k);
  const char* p = form;
  while (*p) {
    const char* amp = strchr(p, '&');
    size_t len = amp ? (size_t)(amp - p) : strlen(p);
    const char* eq = (const char*)memchr(p, '=', len);
    if (eq && (size_t)(eq - p) == kl && !strncmp(p, k, kl)) {
      out = urlDecode(eq + 1, len - kl - 1);
      return true;
    }
    if (!amp) break;
    p = amp + 1;
  }
  return false;
}

static bool usbRead(uint8_t* dst, size_t n) {
  return Serial.readBytes(dst, n) == n;
}

static int fontMask() {   // which of the user's font slots are filled
  int m = 0;
  for (int i = 0; i < assets::fontSlots(); i++) if (assets::font(i)) m |= 1 << i;
  return m;
}

static void usbCommand(char* line) {
  lastInput = lastActivity = millis();
  if (screenDimmed || sleepWarned) wakeScreen();
  if (!strcmp(line, "PING")) {
    Serial.printf("MTGDIAL %s %s\n", FW_BOARD, FW_VERSION);
  } else if (!strcmp(line, "GET")) {
    Serial.print("OK ");
    Serial.println(stateJson());
  } else if (!strncmp(line, "SET ", 4)) {
    uint8_t oldMode = settings.mode;
    const char* form = line + 4;
    String err = applySettings([form](const char* k, String& out) { return formGet(form, k, out); });
    if (err.length()) { Serial.print("ERR "); Serial.println(err); return; }
    if (settings.mode != oldMode) {        // same clean-up as changing mode on the Dial
      if (usesRadio()) startRadio(); else stopRadio();
      pageIdx = 0; cmdIdx = 0; cmdK = 0; atkMask = 0; tableSel = PID_NONE;
      if (isPod()) podChangedAt = millis();
    }
    wantSend = true;
    Serial.println("OK");
  } else if (!strcmp(line, "HIST")) {
    Serial.print("OK ");
    Serial.println(historyJson());
  } else if (!strcmp(line, "IMGINFO")) {
    Serial.printf("OK icons=%lu bgs=%u nbg=%d nicons=%d iconpx=%d anim=%lu animok=%d animpx=%d "
                  "fonts=%d nfonts=%d fontmax=%lu fontscale=%d\n",
                  (unsigned long)assets::iconMaskAll(), (unsigned)assets::hdr.bgMask, assets::numBgs,
                  assets::NUM_ICONS, assets::ICON_PX, (unsigned long)assets::animMax(),
                  assets::anim() ? 1 : 0, HW_HAS_ANIM ? 360 : 0,
                  fontMask(), assets::fontSlots(), (unsigned long)assets::fontMax(), HW_FONT_SCALE);
  } else if (!strcmp(line, "DIAG")) {
    Serial.printf("OK bat=%lu usb=%d enc=%ld heap=%lu psram=%lu\n", (unsigned long)hw::batteryMv(),
                  hw::usbPower() ? 1 : 0, hw::encoder(), (unsigned long)ESP.getFreeHeap(),
                  (unsigned long)ESP.getFreePsram());
  } else if (!strcmp(line, "ICONLIST")) {   // slot=name pairs, so the flasher needs no fixed list
    Serial.print("OK 0=Monarch|1=Initiative|2=Day|3=Night|4=City's Blessing|12=Poison|13=Commander damage");
    for (int c = 0; c < NUM_PCTR; c++)
      if (!(CTRS[c].flags & CF_FLAG) && CTRS[c].icon >= 0 && (CTRS[c].icon < assets::ICONS_LO || assets::hiIcons))
        Serial.printf("|%d=%s", CTRS[c].icon, CTRS[c].name);
    Serial.println();
  } else if (!strncmp(line, "PUT ", 4) || !strncmp(line, "DEL ", 4)) {
    char kind = 0;
    int slot = -1;
    unsigned long len = 0;
    int got = sscanf(line + 4, "%c %d %lu", &kind, &slot, &len);
    bool isBg = kind == 'B';
    if (got < 2 || (kind != 'I' && kind != 'B' && kind != 'A' && kind != 'F')) { Serial.println("ERR bad command"); return; }
    if (!assets::ok()) { Serial.println("ERR no image storage on this firmware"); return; }
    if (kind == 'A' || kind == 'F') {      // startup animation or a font: one blob, any size that fits
      const bool isFont = kind == 'F';
      if (isFont && !assets::fontSlots()) { Serial.println("ERR this device has no room for fonts"); return; }
      if (!isFont && !assets::animMax()) { Serial.println("ERR this device has no room for an animation"); return; }
      if (isFont) dirty = true;
      if (line[0] == 'D') {
        Serial.println((isFont ? assets::removeFont(slot) : assets::removeAnim()) ? "OK" : "ERR erase failed");
        return;
      }
      if (got < 3 || !(isFont ? assets::beginFont(slot, len) : assets::beginAnim(len))) {
        Serial.println(isFont ? "ERR font too big" : "ERR animation too big");
        return;
      }
      auto finish = [&](bool good) { return isFont ? assets::endFont(slot, good) : assets::endAnim(good); };
      uint8_t* buf = (uint8_t*)malloc(USB_CHUNK);
      if (!buf) { finish(false); Serial.println("ERR out of memory"); return; }
      Serial.println("READY");
      uint32_t at = 0;
      bool good = true;
      while (good && at < len) {
        size_t n = min((uint32_t)USB_CHUNK, (uint32_t)(len - at));
        good = usbRead(buf, n) && assets::writeBlob(at, buf, n);
        at += n;
        if (good) Serial.println("K");
      }
      free(buf);
      good = finish(good);
      Serial.println(good ? "OK" : isFont ? "ERR font didn't check out" : "ERR animation didn't check out");
      return;
    }
    if (line[0] == 'D') { Serial.println(assets::remove(isBg, slot) ? "OK" : "ERR bad slot"); dirty = true; return; }
    if (got < 3 || len != (isBg ? assets::BG_BYTES : assets::ICON_BYTES)) { Serial.println("ERR wrong image size"); return; }
    if (!isBg) {
      if (!assets::iconSlotOk(slot)) { Serial.println("ERR bad slot"); return; }
      uint8_t* buf = (uint8_t*)malloc(assets::ICON_BYTES);
      if (!buf) { Serial.println("ERR out of memory"); return; }
      Serial.println("READY");
      bool good = usbRead(buf, assets::ICON_BYTES) && assets::putIcon(slot, buf);
      free(buf);
      Serial.println(good ? "OK" : "ERR write failed");
    } else {
      if (!assets::beginBg(slot)) { Serial.println("ERR bad slot"); return; }
      uint8_t* buf = (uint8_t*)malloc(USB_CHUNK);
      if (!buf) { assets::endBg(slot, false); Serial.println("ERR out of memory"); return; }
      Serial.println("READY");
      uint32_t at = 0;
      bool good = true;
      while (good && at < assets::BG_BYTES) {
        size_t n = min((uint32_t)USB_CHUNK, assets::BG_BYTES - at);
        good = usbRead(buf, n) && assets::writeBg(slot, at, buf, n);
        at += n;
        if (good) Serial.println("K");
      }
      free(buf);
      good = assets::endBg(slot, good);
      Serial.println(good ? "OK" : "ERR transfer failed");
    }
    dirty = true;
  } else if (line[0]) {
    Serial.println("ERR unknown command");
  }
}

static void usbPoll() {
  while (Serial.available()) {
    int c = Serial.read();
    if (c < 0) break;
    if (c == '\n') {
      usbLine[usbLen] = 0;
      usbCommand(usbLine);
      usbLen = 0;
    } else if (c != '\r' && usbLen < sizeof(usbLine) - 1) {
      usbLine[usbLen++] = (char)c;
    }
  }
}

// ======================= Startup =======================
// The flasher's custom animation (Waveshare knob), else a short built-in sweep.
// A tap or a turn skips it.
static bool startupSkipped(long encBase) {
  hw::update();
  return hw::touch().wasPressed() || hw::btnClicked() || hw::encoder() != encBase;
}

static void playStartup() {
  long encBase = hw::encoder();
#if HW_HAS_ANIM
  const assets::AnimHdr* a = assets::anim();
  if (a) {
    M5Canvas frame;
    frame.setPsram(true);
    frame.setColorDepth(16);
    if (frame.createSprite(hw::PW, hw::PH)) {
      for (int i = 0; i < a->frames; i++) {
        uint32_t t0 = millis(), len = 0;
        const uint8_t* jpg = assets::animFrame(a, i, len);
        frame.fillSprite(TFT_BLACK);
        frame.drawJpg(jpg, len, 0, 0, hw::PW, hw::PH);
        hw::pushNative(frame);
        if (i == 0) hw::setBrightness(settings.bright);
        uint32_t wait = i == a->frames - 1 ? a->holdMs : a->frameMs;
        bool skip = false;
        while (!skip && millis() - t0 < wait) { skip = startupSkipped(encBase); delay(4); }
        if (skip) break;
      }
      frame.deleteSprite();
      return;
    }
  }
#endif
  uint16_t col = SEAT_COLORS[settings.seat];
  for (int f = 0; f <= 16; f++) {
    canvas.fillSprite(C_BG);
    arcFrom12(119, 111, f / 16.0f, col);
    if (f >= 8) {
      txt("MTG DIAL", CX, 108, &fonts::FreeSansBold18pt7b, C_TEXT);
      txt("v" FW_VERSION, CX, 142, &fonts::FreeSans9pt7b, C_DIM);
    }
    hw::push(canvas);
    if (f == 0) hw::setBrightness(settings.bright);
    uint32_t t0 = millis();
    while (millis() - t0 < (f == 16 ? 500u : 25u)) {
      if (startupSkipped(encBase)) return;
      delay(4);
    }
  }
}

#if !HW_HAS_BUTTON
// No front button on the knob: a long-press that the page doesn't already use is the
// "hold" (end game). Pages use long-presses for undo (bottom) and +/-10 life (sides).
static bool holdUsedHere(int x, int y) {
  if (colorPicking || orderOpen || endOpen || nameEditing || pickerOpen || titleShowing()) return false;
  Page pg = currentPage();
  if (y >= ZONE_BOTTOM && pageAllowsUndo(pg)) return true;
  if (pg == P_LIFE && y > ZONE_TOP && y < ZONE_BOTTOM && (x < 100 || x > 140)) return true;
  return false;
}
#endif

void setup() {
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);
  Serial.setTimeout(3000);
  hw::begin();
  rxQ = xQueueCreate(16, sizeof(RxItem));
  hw::prepareCanvas(canvas);
  canvas.setColorDepth(16);
  canvas.createSprite(hw::W, hw::H);
  loadAll();
  assets::begin();
  bgSel = prefs.getChar("bg", -1);
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_EXT1) playStartup();   // waking from sleep: straight in
  hw::setBrightness(settings.bright);
  if (usesRadio()) startRadio();
  if (isPod()) podChangedAt = millis();  // rejoining: confirm your color once the pod has been heard
  lastDet = floorDiv(hw::encoder(), ENC_DIV);
  lastInput = lastActivity = millis();
  dirty = true;
}

void loop() {
  hw::update();
  if (netRequest == NET_SETUP && netMode == NET_NONE) startSetupMode();
  if (netRequest == NET_UPDATE && netMode == NET_NONE) runUpdate();
  if (netMode == NET_SETUP) { setupLoop(); return; }
  usbPoll();
  uint32_t now = millis();

  long det = floorDiv(hw::encoder(), ENC_DIV);
  int d = (int)(det - lastDet) * ENC_DIR;
  lastDet = det;
  bool btnHold  = hw::btnHeld();
  bool btnClick = !btnHold && hw::btnClicked();
  auto t = hw::touch();
  bool tap   = t.wasClicked();
  bool tHold = t.wasHold();
#if !HW_HAS_BUTTON
  if (tHold && !holdUsedHere(t.x, t.y)) { btnHold = true; tHold = false; }
#endif
  int  swipe = 0;
  if (t.wasFlicked()) {
    int dx = t.distanceX(), dy = t.distanceY();
    if (abs(dx) >= SWIPE_MIN && abs(dx) > abs(dy)) swipe = dx < 0 ? 1 : -1;
  }

  // Your own input resets both idle clocks; on a dim screen it only wakes it.
  if (d || btnHold || btnClick || tap || tHold || swipe) {
    lastInput = lastActivity = now;
    if (screenDimmed || sleepWarned) {
      wakeScreen();
      d = 0; btnHold = btnClick = tap = tHold = false; swipe = 0;
    }
  }
  if (spinning) { d = 0; tap = tHold = false; swipe = 0; btnClick = false; }

  if (colorPicking) {                              // joining a pod: pick a free color first
    if (d) { colorTurn(d); beep(4000, 8); }
    if (tap || btnClick) colorConfirm();
  } else if (orderOpen) {                          // host placing colors seat by seat
    if (d) { orderCand += d > 0 ? 1 : -1; if (orderCand < 0) orderCand += 60; beep(4000, 8); dirty = true; }
    if (tap) orderPlace();
    if (btnClick || btnHold) { orderOpen = false; dirty = true; }
  } else if (btnHold) {                            // end game, from anywhere
    if (nameEditing) finishNameEdit();
    pickerOpen = false;
    titleUntil = 0;
    endOpen = true;
    endSel = 0;
    dirty = true;
  } else if (endOpen) {
    if (d) { endSel += d > 0 ? 1 : -1; beep(4000, 8); dirty = true; }
    if (btnClick) { endOpen = false; dirty = true; }
    else if (tap) { endOpen = false; confirmEndGame(); }
  } else if (nameEditing) {
    if (d) nameTurn(d);
    if (tap) nameNext();
    if (btnClick) finishNameEdit();
  } else if (pickerOpen) {
    if (d || swipe) {
      int step = d ? d : swipe;
      for (int k = 0; k < abs(step); k++) pickerIdx = nextVisibleSection(pickerIdx, step > 0 ? 1 : -1);
      pickerAt = now;
      beep(4000, 8);
      dirty = true;
    }
    if (btnClick || tap) {
      pickerOpen = false;
      goToSection(pickerIdx);
    } else if (now - pickerAt > PICKER_MS) {
      pickerOpen = false;
      dirty = true;
    }
  } else {
    Page pg = currentPage();
    if (btnClick) {
      pickerOpen = true;
      pickerIdx  = secIdx;
      pickerAt   = now;
      titleUntil = 0;
      dirty = true;
    } else if (swipe) {
      goToPage(pageIdx + swipe, true);
    } else {
      if (d) {
        titleUntil = 0;
        handleRotate(d);
        beep(4000, 8);
        dirty = true;
      }
      if (tap) {
        if (titleShowing()) titleUntil = 0;
        else handleTap(t.x, t.y);
        dirty = true;
      }
      if (tHold && !titleShowing()) {
        if (t.y >= ZONE_BOTTOM && pageAllowsUndo(pg)) {
          undoLast();
        } else if (pg == P_LIFE && t.y > ZONE_TOP && t.y < ZONE_BOTTOM && (t.x < 100 || t.x > 140)) {
          holdDir = t.x < 100 ? -10 : 10;
          changeLife(holdDir);
          holdNextAt = now + HOLD_REPEAT_MS;
        }
      }
    }
  }
  if (holdDir) {
    if (!t.isPressed()) holdDir = 0;
    else if (t.isHolding() && (int32_t)(now - holdNextAt) >= 0) {
      changeLife(holdDir);
      holdNextAt = now + HOLD_REPEAT_MS;
      lastInput = lastActivity = now;
    }
  }

  processRx();
  updateSpin(now);
  if (podChangedAt && now - podChangedAt > 2500 && isPod() && !colorPicking) {  // heard the pod; pick a color
    podChangedAt = 0;
    if (!(currentPage() == P_SETTINGS && setItem == S_POD && now - lastInput < 2500)) openColorPicker();
    else podChangedAt = now;
  }

  if (isPod() && radioOn) {
    if ((wantSend && now - lastSend > SEND_THROTTLE_MS) || now - lastSend > BROADCAST_MS) {
      sendState();
      lastSend = now;
      wantSend = false;
    }
  }

  if (gameSaveAt && (int32_t)(now - gameSaveAt) >= 0) { saveGame(); gameSaveAt = 0; }
  if (setSaveAt && (int32_t)(now - setSaveAt) >= 0)   { saveSettings(); setSaveAt = 0; }

  // Turn timer alert on your own turn
  if (game.round && game.active == 0 && !isWatch() && !timeUpAlerted) {
    uint32_t lim = (uint32_t)TURN_LIMITS[settings.turnLimit] * 60000UL;
    if (lim && gameClock() - game.turnStartMs >= lim) {
      timeUpAlerted = true;
      showToast("Time's up", C_BAD);
      beep(1000, 400);
    }
  }

  if (deltaVal && now - deltaAt > DELTA_SHOW_MS) { deltaVal = 0; dirty = true; }
  if (toastUntil && (int32_t)(now - toastUntil) >= 0) { toastUntil = 0; dirty = true; }
  if (titleUntil && (int32_t)(now - titleUntil) >= 0) { titleUntil = 0; dirty = true; }
  if (undoPillUntil && (int32_t)(now - undoPillUntil) >= 0) { undoPillUntil = 0; dirty = true; }
  if (now - lastPeriodic > 1000) {
    lastPeriodic = now;
    if (usesRadio() || sleepWarned || colorPicking || currentPage() == P_TURN) dirty = true;
#if HW_HAS_BATTERY
    static int shownPct = -2;
    int pct = hw::batteryPct();
    if (pct != shownPct) { shownPct = pct; if (currentPage() == P_LIFE) dirty = true; }
    if (currentPage() == P_SETTINGS && setItem == S_UPDATE) dirty = true;   // live voltage
#endif
  }
  updateIdle(now);

  if (dirty) { draw(); dirty = false; }
  delay(5);
}
